/* Lifetime product admission counts. An attempt has exactly one outcome. */
enum { TX_NONE, TX_CLOSING, TX_UNSUB, TX_QUEUE, TX_PHYSICAL,
       TX_LIB3, TX_LIB_OTHER, TX_OK, TX_COUNT };
static uint32_t s_tx_counts[TX_COUNT];
static int s_tx_last;
static int tx_count(unsigned kind,int rc)
{
    unsigned token=rtos_enter_critical();
    ++s_tx_counts[kind]; s_tx_last=rc;
    rtos_exit_critical(token);
    return rc;
}
static void tx_counts_log(void)
{
    uint32_t counts[TX_COUNT];
    unsigned token=rtos_enter_critical();
    memcpy(counts,s_tx_counts,sizeof(counts)); int last=s_tx_last;
    rtos_exit_critical(token);
    BK_LOGI(TAG,"XLC tx ok=%u none=%u close=%u unsub=%u q=%u phy=%u lib3=%u other=%u last=%d\n",
        counts[TX_OK],counts[TX_NONE],counts[TX_CLOSING],counts[TX_UNSUB],
        counts[TX_QUEUE],counts[TX_PHYSICAL],counts[TX_LIB3],counts[TX_LIB_OTHER],last);
}
