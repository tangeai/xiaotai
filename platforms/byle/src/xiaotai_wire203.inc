/* lnwifi TX, AA 55, network-order length including command, CRC over
 * command and body. One UART consumer. Never retain payloads. */
typedef struct {
    unsigned short left, crc;
    unsigned char phase, cmd, hi;
} wire203_t;

static unsigned crc203(unsigned crc, unsigned ch)
{
    /* CRC-16/XMODEM, polynomial 0x1021, seed zero. */
    unsigned x=(crc>>8)^ch;
    x^=x>>4;
    return ((crc<<8)^(x<<12)^(x<<5)^x)&65535U;
}

static int byte203(wire203_t *w,unsigned char ch)
{
    switch(w->phase){
    case 0:
        if(ch==0xaa)w->phase=1;
        else return -2;
        break;
    case 1:
        if(ch==0x55)w->phase=2;
        else {w->phase=ch==0xaa;return -2;}
        break;
    case 2:w->hi=ch;w->phase=3;break;
    case 3:
        w->left=(w->hi<<8)|ch;
        if(!w->left || w->left>4096){w->phase=0;return -3;}
        w->crc=0;w->phase=4;break;
    case 4:case 5:
        if(w->phase==4)w->cmd=ch;
        w->crc=crc203(w->crc,ch);
        w->phase=--w->left ? 5 : 6;
        break;
    case 6:w->hi=ch;w->phase=7;break;
    default:
        w->phase=0;
        return w->crc==((w->hi<<8)|ch) ? (w->cmd?w->cmd:256) : -1;
    }
    return 0;
}
