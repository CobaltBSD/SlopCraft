/* unixcheck stub: OpenBSD's struct uvmexp, the fields src/memprofile.c reads (the real one has some hundred more,
 * all int) */
#ifndef SC_STUB_UVMEXP_H
#define SC_STUB_UVMEXP_H
struct uvmexp {
    int pagesize;
    int pagemask;
    int pageshift;
    int npages;
    int free;
    int active;
    int inactive;
    int paging;
    int wired;
};
#endif
