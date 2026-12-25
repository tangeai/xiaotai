// SPDX-License-Identifier: MIT
#include "xiaotai/inference.h"
#if defined(XIAOTAI_HAL_INFERENCE) && XIAOTAI_HAL_INFERENCE
#include "xiaotai/port/inference.h"
#include "xiaotai/port/mem.h"
#include <errno.h>

struct xt_detector { VisionPerson *impl; };
int xt_detector_open(xt_detector_t **out)
{
    if (!out || *out) return -EINVAL;
    xt_detector_t *d=xiaotai_mem_alloc(XIAOTAI_MEM_BULK,sizeof(*d));
    if (!d) return -ENOMEM;
    d->impl=NULL;
    int rc=xt_port_person_open(&d->impl);
    if (rc || !d->impl) { xiaotai_mem_free(d); return rc?rc:-ENOSYS; }
    *out=d;
    return 0;
}
int xt_detector_run(xt_detector_t *d,const uint8_t *rgb,unsigned w,unsigned h,
                    xt_detection_t out[XT_DETECTIONS_MAX])
{
    if (!d || !rgb || !out) return -EINVAL;
    XtPortBox boxes[XT_PORT_PEOPLE];
    int n=xt_port_person_run(d->impl,rgb,w,h,boxes);
    if (n>XT_PORT_PEOPLE || n>XT_DETECTIONS_MAX) return -EOVERFLOW;
    for (int i=0;i<n;++i) {
        XtPortBox b=boxes[i];
        out[i]=(xt_detection_t){b.x0,b.y0,b.x1,b.y1,b.score};
    }
    return n;
}
void xt_detector_close(xt_detector_t **out)
{
    if (!out || !*out) return;
    xt_port_person_close((*out)->impl);
    xiaotai_mem_free(*out);
    *out=NULL;
}
#endif /* XIAOTAI_HAL_INFERENCE */
