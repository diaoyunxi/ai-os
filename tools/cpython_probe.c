/* ==========================================================================
 * AI OS 目标 ABI 的 CPython 核心代码探针（tools/ci-cpython-check.sh 编译）
 *
 * 用与 CPython 核心相同的 C 级别假设（Py_ssize_t / PyObject 头布局、
 * 静态分配、无动态加载、无线程）编译到 AI OS 用户态，验证 stub libc 与
 * 交叉目标能承载 Python 核心 C 代码；完整 CPython configure/make 由
 * tools/build-cpython.sh 在 .github/workflows/cross-full.yml 中执行。
 * ========================================================================== */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ai/syscall.h>

typedef intptr_t Py_ssize_t;
typedef struct _typeobject { Py_ssize_t tp_basicsize; } PyTypeObject;
typedef struct {
    Py_ssize_t ob_refcnt;
    PyTypeObject *ob_type;
} PyObject;

_Static_assert(sizeof(Py_ssize_t) == 8, "AI OS target must be 64-bit");
_Static_assert(sizeof(void *) == 8, "AI OS target must be LP64");
_Static_assert(sizeof(PyObject) == 16, "CPython object header layout");

static PyTypeObject int_type;
static char arena[64 * 1024];       /* 模拟 CPython 的小对象 arena */

static PyObject *obj_new(PyTypeObject *type)
{
    static Py_ssize_t used;
    if ((size_t)(used + (Py_ssize_t)sizeof(PyObject)) > sizeof(arena)) return 0;
    PyObject *o = (PyObject *)(void *)(arena + used);
    used += (Py_ssize_t)sizeof(PyObject);
    o->ob_refcnt = 1;
    o->ob_type = type;
    return o;
}

int main(void)
{
    PyObject *a = obj_new(&int_type);
    PyObject *b = obj_new(&int_type);
    char buf[160];
    snprintf(buf, sizeof(buf),
             "AI OS CPython core probe: Py_ssize_t=%d PyObject=%d objs=%d arena=%d\n",
             (int)sizeof(Py_ssize_t), (int)sizeof(PyObject),
             (int)((a != 0) + (b != 0)), (int)sizeof(arena));
    ai_syscall3(AI_SYS_WRITE, 1, (uint64_t)(uintptr_t)buf, strlen(buf));
    ai_syscall3(AI_SYS_EXIT, 0, 0, 0);
    return 0;
}
