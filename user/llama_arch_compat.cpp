/* P19 compat：上游 llama-impl.cpp 的 ::format() 接口在本系统的实现。
 *
 * llama-arch.cpp（未修改上游源码）的 LLM_KV::operator() 与
 * LLM_TN_IMPL::str() 调 ::format(fmt, ...)。上游 llama-impl.cpp 里该
 * 函数与 llama-mmap.h / logging / gguf_kv_to_str 等大量周边绑定在一起，
 * 本阶段只引入接口语义：用 sysroot vsnprintf 做 %s/%d 渲染后构造
 * mini-std::string。这是**本系统的配套实现，不是上游源码**，如实标注。
 *
 * 参考值由 tools/make_llama_arch_ref.py 独立解析上游源码文本重算，
 * 不依赖本文件的正确性自证。 */
#include "llama-impl.h"
#include <stdarg.h>
#include <stdio.h>
#include <string>

std::string format(const char * fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return std::string(buf);
}
