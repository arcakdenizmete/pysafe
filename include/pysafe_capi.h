#ifndef PYSAFE_CAPI_H
#define PYSAFE_CAPI_H

/*
 * PySafeVM Native C-Extension ABI Header (Pure C, ZERO Python.h, ZERO libpython)
 * Binary-compatible with CPython 3.14 C-API layout so extensions compiled with
 * this header (or pre-built third-party extensions) run directly on PySafeVM.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int64_t Py_ssize_t;

typedef struct _object {
    int64_t ob_refcnt;
    void* ob_type;
} PyObject;

typedef PyObject* (*PyCFunction)(PyObject*, PyObject*);
typedef PyObject* (*PyCFunctionFast)(PyObject*, PyObject* const*, Py_ssize_t);

typedef struct PyMethodDef {
    const char* ml_name;
    PyCFunction ml_meth;
    int ml_flags;
    const char* ml_doc;
} PyMethodDef;

typedef struct PyModuleDef_Base {
    PyObject ob_base;
    PyObject* (*m_init)(void);
    Py_ssize_t m_index;
    PyObject* m_copy;
} PyModuleDef_Base;

typedef struct PyModuleDef_Slot {
    int slot;
    void* value;
} PyModuleDef_Slot;

#define Py_mod_create 1
#define Py_mod_exec   2

typedef struct PyModuleDef {
    PyModuleDef_Base m_base;
    const char* m_name;
    const char* m_doc;
    Py_ssize_t m_size;
    PyMethodDef* m_methods;
    PyModuleDef_Slot* m_slots;
    void* m_traverse;
    void* m_clear;
    void* m_free;
} PyModuleDef;

PyObject* PyModuleDef_Init(PyModuleDef* def);

#define PyModuleDef_HEAD_INIT { { 1, NULL }, NULL, 0, NULL }
#define METH_VARARGS  0x0001
#define METH_KEYWORDS 0x0002
#define METH_NOARGS   0x0004
#define METH_O        0x0008
#define METH_FASTCALL 0x0080
#define PyMODINIT_FUNC PyObject*
#define PYSAFE_API_VERSION 1013

extern PyObject* PyExc_TypeError;
extern PyObject* PyExc_ValueError;
extern PyObject* PyExc_RuntimeError;

PyObject* PyModule_Create2(PyModuleDef* def, int apiver);
#define PyModule_Create(def) PyModule_Create2((def), PYSAFE_API_VERSION)
int PyModule_AddIntConstant(PyObject* mod, const char* name, long val);
int PyModule_AddStringConstant(PyObject* mod, const char* name, const char* val);

int PyArg_ParseTuple(PyObject* args, const char* fmt, ...);
PyObject* Py_BuildValue(const char* fmt, ...);

PyObject* PyLong_FromLong(long v);
PyObject* PyFloat_FromDouble(double v);
double PyFloat_AsDouble(PyObject* o);
PyObject* PyUnicode_FromString(const char* s);
Py_ssize_t PyList_Size(PyObject* list);
PyObject* PyList_GetItem(PyObject* list, Py_ssize_t i);
PyObject* PyDict_New(void);
int PyDict_SetItemString(PyObject* d, const char* key, PyObject* val);
PyObject* PyNumber_Add(PyObject* a, PyObject* b);
void PyErr_SetString(PyObject* exc, const char* msg);

/* Exact CPython 3.14 x86-64 PyTypeObject (416 bytes, zero Python.h) */
typedef struct _typeobject {
    int64_t ob_refcnt;
    struct _typeobject* ob_type;
    int64_t ob_size;
    const char* tp_name;
    Py_ssize_t tp_basicsize;
    Py_ssize_t tp_itemsize;
    void (*tp_dealloc)(PyObject*);
    Py_ssize_t tp_vectorcall_offset;
    void* tp_getattr;
    void* tp_setattr;
    void* tp_as_async;
    PyObject* (*tp_repr)(PyObject*);
    void* tp_as_number;
    void* tp_as_sequence;
    void* tp_as_mapping;
    int64_t (*tp_hash)(PyObject*);
    PyObject* (*tp_call)(PyObject*, PyObject*, PyObject*);
    PyObject* (*tp_str)(PyObject*);
    PyObject* (*tp_getattro)(PyObject*, PyObject*);
    int (*tp_setattro)(PyObject*, PyObject*, PyObject*);
    void* tp_as_buffer;
    unsigned long tp_flags;
    const char* tp_doc;
    void* tp_traverse;
    void* tp_clear;
    PyObject* (*tp_richcompare)(PyObject*, PyObject*, int);
    Py_ssize_t tp_weaklistoffset;
    PyObject* (*tp_iter)(PyObject*);
    PyObject* (*tp_iternext)(PyObject*);
    PyMethodDef* tp_methods;
    void* tp_members;
    void* tp_getset;
    struct _typeobject* tp_base;
    PyObject* tp_dict;
    void* tp_descr_get;
    void* tp_descr_set;
    Py_ssize_t tp_dictoffset;
    int (*tp_init)(PyObject*, PyObject*, PyObject*);
    PyObject* (*tp_alloc)(struct _typeobject*, Py_ssize_t);
    PyObject* (*tp_new)(struct _typeobject*, PyObject*, PyObject*);
    void (*tp_free)(void*);
    void* tp_is_gc;
    PyObject* tp_bases;
    PyObject* tp_mro;
    PyObject* tp_cache;
    void* tp_subclasses;
    PyObject* tp_weaklist;
    void (*tp_del)(PyObject*);
    unsigned int tp_version_tag;
    void (*tp_finalize)(PyObject*);
    void* tp_vectorcall;
    unsigned char tp_watched;
    uint16_t tp_versions_used;
} PyTypeObject;

#define PyVarObject_HEAD_INIT(type, size) 1, (type), (size),
#define Py_TPFLAGS_BASETYPE (1UL << 10)
#define Py_TPFLAGS_READY    (1UL << 12)
#define Py_TPFLAGS_DEFAULT  0UL

int PyType_Ready(PyTypeObject* type);
PyObject* PyType_GenericAlloc(PyTypeObject* type, Py_ssize_t nitems);
PyObject* PyType_GenericNew(PyTypeObject* type, PyObject* args, PyObject* kwds);
int PyModule_AddType(PyObject* mod, PyTypeObject* type);
void* PyCapsule_Import(const char* name, int no_block);

/* Exact CPython 3.14 PyDateTime_CAPI (15 pointers, zero Python.h) */
typedef struct {
    PyTypeObject* DateType;
    PyTypeObject* DateTimeType;
    PyTypeObject* TimeType;
    PyTypeObject* DeltaType;
    PyTypeObject* TZInfoType;
    PyObject* TimeZone_UTC;
    PyObject* (*Date_FromDate)(int, int, int, PyTypeObject*);
    PyObject* (*DateTime_FromDateAndTime)(int, int, int, int, int, int, int, PyObject*, PyTypeObject*);
    PyObject* (*Time_FromTime)(int, int, int, int, PyObject*, PyTypeObject*);
    PyObject* (*Delta_FromDelta)(int, int, int, int, PyTypeObject*);
    PyObject* (*TimeZone_FromTimeZone)(PyObject*, PyObject*);
    PyObject* (*DateTime_FromTimestamp)(PyObject*, PyObject*, PyObject*);
    PyObject* (*Date_FromTimestamp)(PyObject*, PyObject*);
    PyObject* (*DateTime_FromDateAndTimeAndFold)(int, int, int, int, int, int, int, PyObject*, int, PyTypeObject*);
    PyObject* (*Time_FromTimeAndFold)(int, int, int, int, PyObject*, int, PyTypeObject*);
} PyDateTime_CAPI;

#ifdef __cplusplus
}
#endif

#endif /* PYSAFE_CAPI_H */
