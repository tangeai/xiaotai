// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/analysis_service.h"
int xt_analysis_start(void);
void xt_analysis_authorize(uint32_t epoch,const char *url,const char *id,const char *token);
void xt_analysis_stop(void);
bool xt_analysis_id(const char *id);
int xt_analysis_parse(const char *data,size_t size,const char *device,const char *request,XtAnalysisEvent *e);
