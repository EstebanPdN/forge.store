// Do not disable date, signature, CA or hostname verification. The local build's
// timestamp is a lower bound for TLS only, useful for consoles left at 2011/2000.
// The system clock/display is never changed. Future clocks still fail closed.
#ifndef FORGE_BUILD_UNIX
#error "Build with 3ds/build.sh to supply the TLS build timestamp"
#endif
static int compare_date(const mbedtls_x509_time *t) {
    time_t now = time(NULL);
    if (now < FORGE_BUILD_UNIX)
        now = FORGE_BUILD_UNIX;
    struct tm tm;
    gmtime_r(&now, &tm);
    int a[] = {t->year, t->mon, t->day, t->hour, t->min, t->sec};
    int b[] = {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec};
    for (int i = 0; i < 6; i++)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}
int __wrap_mbedtls_x509_time_is_past(const mbedtls_x509_time *t) { return compare_date(t) < 0; }
int __wrap_mbedtls_x509_time_is_future(const mbedtls_x509_time *t) { return compare_date(t) > 0; }
