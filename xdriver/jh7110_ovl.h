/* X video (Xv) on the JH7110 display controller's overlay plane */
#ifndef JH7110_OVL_H
#define JH7110_OVL_H

#include <xf86xv.h>

XF86VideoAdaptorPtr jh7110_ovl_init(ScreenPtr screen);

#endif
