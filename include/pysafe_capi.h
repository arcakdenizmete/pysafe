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

#ifdef __cplusplus
}
#endif

#endif /* PYSAFE_CAPI_H */
