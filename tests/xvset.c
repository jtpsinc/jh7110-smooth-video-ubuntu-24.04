/*
 * Read or set an attribute of the first Xv output:  xvset NAME [VALUE]
 * gcc -O2 -Wall xvset.c -l:libXv.so.1 -l:libX11.so.6 -o xvset   (needs no -dev packages)
 */
#include <stdio.h>
#include <stdlib.h>

typedef struct _XDisplay Display;
typedef unsigned long XID;
typedef struct {
    XID base_id; unsigned long num_ports; char type; char *name;
    unsigned long num_formats; void *formats; unsigned long num_adaptors;
} XvAdaptorInfo;

extern Display *XOpenDisplay(const char *);
extern XID XDefaultRootWindow(Display *);
extern unsigned long XInternAtom(Display *, const char *, int);
extern int XSync(Display *, int);
extern int XvQueryAdaptors(Display *, XID, unsigned int *, XvAdaptorInfo **);
extern int XvSetPortAttribute(Display *, XID, unsigned long, int);
extern int XvGetPortAttribute(Display *, XID, unsigned long, int *);

int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(NULL);
    XvAdaptorInfo *a;
    unsigned int n = 0;
    unsigned long atom;
    int v = -1;

    if (argc < 2 || !d || XvQueryAdaptors(d, XDefaultRootWindow(d), &n, &a) || !n) {
        fprintf(stderr, "usage: xvset NAME [VALUE], on a display with an Xv output\n");
        return 1;
    }
    atom = XInternAtom(d, argv[1], 0);
    if (argc > 2)
        XvSetPortAttribute(d, a[0].base_id, atom, atoi(argv[2]));
    XSync(d, 0);
    XvGetPortAttribute(d, a[0].base_id, atom, &v);
    printf("%s: %s = %d\n", a[0].name, argv[1], v);
    return 0;
}
