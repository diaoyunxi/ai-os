/* P14：meta 后端（ggml-backend-meta.cpp，2767 行）尚未接入 AI OS。
   上游 ggml-backend.cpp 在 buffer 查询/sched 初始化等路径会调用这 3 个
   符号；这里如实返回 false / 空操作，让上游走非 meta 的正常分支。
   宿主回归与 AI OS 交叉编译共用本文件，未修改任何上游源码。 */
#include <stdbool.h>

bool ggml_backend_buffer_is_meta(void *buf) { (void)buf; return false; }
bool ggml_backend_is_meta(void *backend) { (void)backend; return false; }
void ggml_backend_meta_buffer_set_usage(void *buffer, int usage)
{ (void)buffer; (void)usage; }
