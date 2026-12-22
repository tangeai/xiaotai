/* A WHIP command can precede publication of the new SDK handle or the
 * CONNECTED event. Keep only its opcode and opaque identity. Never borrow
 * an unadopted handle or retain a payload. No atomics under the SMP lock. */
static struct {
    unsigned generation, command;
    tirtc_conn_t connection;
} voip_gate;

static void voip_arm(unsigned generation)
{
    unsigned token = rtos_enter_critical();
    voip_gate.generation = generation;
    voip_gate.command = 0;
    voip_gate.connection = NULL;
    rtos_exit_critical(token);
}

static bool voip_hold(tirtc_conn_t connection, unsigned command)
{
    if (!connection || (command != 0x2000U && command != 0x2001U)) return false;
    unsigned token = rtos_enter_critical();
    bool hold = voip_gate.generation && (!voip_gate.connection ||
                                        voip_gate.connection == connection);
    if (hold) {
        voip_gate.connection = connection;
        if (voip_gate.command != 0x2001U) voip_gate.command = command;
    }
    rtos_exit_critical(token);
    return hold;
}

static void voip_forget(tirtc_conn_t connection)
{
    unsigned token = rtos_enter_critical();
    if (voip_gate.connection == connection) {
        voip_gate.connection = NULL;
        voip_gate.command = 0;
    }
    rtos_exit_critical(token);
}

static unsigned voip_take(unsigned generation, tirtc_conn_t connection)
{
    unsigned token = rtos_enter_critical();
    unsigned command = 0;
    if (voip_gate.generation == generation) {
        if (connection && voip_gate.connection == connection)
            command = voip_gate.command;
        voip_gate.generation = voip_gate.command = 0;
        voip_gate.connection = NULL;
    }
    rtos_exit_critical(token);
    return command;
}
