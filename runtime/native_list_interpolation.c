#include "runtime.h"
#include "format_layout.h"

typedef size_t (*NativeRealText)(char *, double, bool);

static size_t list_real_text(char *text,double value,bool single) {
    return real_text(text,value,single);
}

static bool append_text(unsigned char *out,size_t *total,size_t limit,const char *text,size_t size) {
    size_t next;
    if (!format_length_step(*total,limit,size,&next)) return false;
    if (out && size) move_bytes(out+*total,text,size);
    *total=next;
    return true;
}

static bool render_scalar(unsigned char *out,size_t *total,size_t limit,
                          uint64_t bits,Type type,NativeRealText real) {
    char scratch[48];
    if (type==BOOL) return append_text(out,total,limit,bits?"true":"false",bits?4:5);
    size_t size;
    if (floating(type)) {
        if (!real) return false;
        size=real(scratch,real_bits(bits),type==F32);
    } else {
        if (!integer(type)) return false;
        bool sign=negative(type,bits);
        size=decimal(scratch,sign?-bits:bits,sign);
    }
    return append_text(out,total,limit,scratch,size);
}

/* Every variable-length part is a raw pointer/count pair. The declared
 * element type determines the load width and numerical representation;
 * no part carries an owner, stride or generic Value packet. */
static bool render_list_parts(unsigned char *out,size_t *length,size_t limit,
                              const uint64_t *parts,unsigned count,const unsigned char *types,
                              NativeRealText real) {
    size_t total=0;
    for (unsigned j=0;j<count;++j) {
        Type type=unqualified(types[j]);
        uint64_t bits=*parts++;
        if (byte_string(type)) {
            if (!append_text(out,&total,limit,(const char *)(uintptr_t)bits,(size_t)*parts++)) return false;
        } else if (format_scalar_list(type)) {
            const unsigned char *data=(const unsigned char *)(uintptr_t)bits;
            size_t cells=*parts++;
            Type item=unqualified(element(type));
            unsigned width=element_bytes(item);
            if (!append_text(out,&total,limit,"[",1)) return false;
            for (size_t k=0;k<cells;++k) {
                if (k && !append_text(out,&total,limit,", ",2)) return false;
                if (!render_scalar(out,&total,limit,scalar_cell_bits(data+k*width,item),item,real)) return false;
            }
            if (!append_text(out,&total,limit,"]",1)) return false;
        } else if (!render_scalar(out,&total,limit,bits,type,real)) return false;
    }
    *length=total;
    return true;
}

static inline __attribute__((always_inline)) int list_format_parts(State *s,unsigned char **dst,
     const uint64_t *parts,unsigned count,const unsigned char *types,NativeRealText real,bool unique) {
    size_t length;
    if (!render_list_parts(NULL,&length,MAX_LENGTH,parts,count,types,real)) return failure(s,E_MEMORY);
    Allocation *fresh=unique?acquire_unique(s,TEXT_PREFIX+length+1):acquire(s,TEXT_PREFIX+length+1);
    if (!fresh) return failure(s,E_MEMORY);
    unsigned char *header=fresh->data;
    size_t written;
    if (!render_list_parts(header+TEXT_PREFIX,&written,length,parts,count,types,real) || written!=length) {
        release_whole_text_selected(header,unique);
        return failure(s,E_MEMORY);
    }
    __builtin_memcpy(header,&length,TEXT_PREFIX);
    header[TEXT_PREFIX+length]=0;
    release_whole_text_selected(*dst,unique);
    *dst=header;
    return OK;
}

#define LIST_PARTS(name,real,unique) \
int name(State *s,unsigned char **dst,const uint64_t *parts,unsigned count,const unsigned char *types) { \
    return list_format_parts(s,dst,parts,count,types,real,unique); \
}
LIST_PARTS(rt_format_native_list_parts_plain,NULL,false)
LIST_PARTS(rt_format_native_list_parts,list_real_text,false)
LIST_PARTS(rt_unique_format_native_list_parts_plain,NULL,true)
LIST_PARTS(rt_unique_format_native_list_parts,list_real_text,true)
#undef LIST_PARTS

static int list_fixed_parts(State *s,unsigned char **dst,const uint64_t *parts,unsigned char *scratch,
                            unsigned info,const unsigned char *types,NativeRealText real) {
    size_t length,capacity;
    if (!format_fixed_capacity(info>>16,&capacity)) return failure(s,P_STACK);
    if (!render_list_parts(scratch+TEXT_PREFIX,&length,capacity,parts,info&TEXT_PARTS,types,real))
        return failure(s,P_STACK);
    __builtin_memcpy(scratch,&length,TEXT_PREFIX);
    scratch[TEXT_PREFIX+length]=0;
    *dst=scratch;
    return OK;
}

int rt_format_native_list_fixed_plain(State *s,unsigned char **dst,const uint64_t *parts,unsigned char *scratch,
                                      unsigned info,const unsigned char *types) {
    return list_fixed_parts(s,dst,parts,scratch,info,types,NULL);
}
int rt_format_native_list_fixed(State *s,unsigned char **dst,const uint64_t *parts,unsigned char *scratch,
                                unsigned info,const unsigned char *types) {
    return list_fixed_parts(s,dst,parts,scratch,info,types,list_real_text);
}
