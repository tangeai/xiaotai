// SPDX-License-Identifier: MIT
#pragma once
#ifdef EXTERNAL_XCLK
#define XIAOTAI_DVP_ROUTE {{39,40,41,42,15,16,48,47},46,38,45,-1,24000000,0,0}
#else
#define XIAOTAI_DVP_ROUTE {{16,18,8,17,15,6,4,9},3,46,7,5,20000000,1,1}
#endif
