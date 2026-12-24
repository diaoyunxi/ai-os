/* ==========================================================================
 * P29：未修改上游 llama-sampler.cpp 在 AI OS 目标 ABI 的运行时适配层。
 *
 * **配套实现，不是上游源码**：上游 llama-sampler.cpp 依赖 llama-impl.cpp /
 * llama.cpp 提供的少量宿主服务，AI OS 没有这些单元，这里按真实语义补齐：
 *   - time_meas        : 用 ggml_time_us() 计时（与上游 llama-impl.cpp 同口径）
 *   - llama_log_internal: 如实转发到 libc printf 风格的 vprintf
 *   - llama_log_callback_default : 同上
 *
 * 不伪造成功、不静默吞掉错误：未实现的后端路径由 --gc-sections 丢弃，
 * 不做假桩。上游 sampler.cpp 原文一行未改。
 * ========================================================================== */
#include "ggml.h"
#include "llama-impl.h"
#include <cstdio>
#include <stdarg.h>
#include <cstdint>

void llama_log_callback_default(ggml_log_level level, const char * text, void * /*user_data*/)
{
    (void)level;
    if (text) fputs(text, stdout);
}

void llama_log_internal(ggml_log_level level, const char * format, ...)
{
    (void)level;
    va_list args;
    va_start(args, format);
    vfprintf(stdout, format, args);
    va_end(args);
}

time_meas::time_meas(int64_t & t_acc, bool disable)
    : t_start_us(disable ? 0 : ggml_time_us()), t_acc(t_acc) {}

time_meas::~time_meas()
{
    if (t_start_us) t_acc += ggml_time_us() - t_start_us;
}
