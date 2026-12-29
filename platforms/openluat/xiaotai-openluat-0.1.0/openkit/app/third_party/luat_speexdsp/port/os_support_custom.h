#ifndef AIR_SPEEX_STORAGE_H
#define AIR_SPEEX_STORAGE_H
extern void *air_dsp_alloc(int);
extern void air_dsp_fault(void);
#define OVERRIDE_SPEEX_ALLOC
#define OVERRIDE_SPEEX_FREE
#define OVERRIDE_SPEEX_FATAL
#define OVERRIDE_SPEEX_WARNING
#define OVERRIDE_SPEEX_WARNING_INT
#define OVERRIDE_SPEEX_NOTIFY
#define OVERRIDE_SPEEX_PUTC
static inline void *speex_alloc(int n){return air_dsp_alloc(n);}
static inline void speex_free(void *p){(void)p;} /* released as one bank at close */
static inline void _speex_fatal(const char *s,const char *f,int n){(void)s;(void)f;(void)n;air_dsp_fault();}
static inline void speex_warning(const char *s){(void)s;}
static inline void speex_warning_int(const char *s,int n){(void)s;(void)n;}
static inline void speex_notify(const char *s){(void)s;}
static inline void _speex_putc(int v,void *p){(void)v;(void)p;}
#endif
