// SPDX-License-Identifier: MIT
#ifdef HOSTED_FORCED_HEADER
#error "Hosted forced include leaked to unrelated port sources"
#endif

int hosted_consumer(void);

int main(void)
{
    return hosted_consumer() != 1;
}
