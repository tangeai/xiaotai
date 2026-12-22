/* Both routes use the same single 16 kHz SSP worker. Reset before ADC start.
 * Each group has one writer. The summary task reads only after close. */
static struct {
    unsigned floor_bins[5], idle, unsafe, wechat;
    unsigned resumes, muted, gain, adc;
} voice204;

static int voice204_enabled(unsigned mode, unsigned round)
{
    return (mode == 3 && round == 0) || (mode == 7 && round == 4);
}

/* An empty DAC after a long playback pause is expected. A partial read,
 * failed read, or missing reference in the echo tail is always unsafe. */
static int voice204_missing(unsigned now, unsigned last, int got)
{
    return got != 0 || (last && now - last < 400U);
}

static void voice204_floor(unsigned floor)
{
    unsigned bin = floor < 128U*128 ? 0 : floor < 256U*256 ? 1 :
                   floor < 512U*512 ? 2 : floor < 768U*768 ? 3 : 4;
    voice204.floor_bins[bin]++;
}
