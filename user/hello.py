# 交叉编译到 AI OS 的 CPython 示例程序（中英文输出）
# 由 build/cpython/python.aielf 以冻结模块方式执行。

def banner(title, items):
    print("{}  {}".format(title, " / ".join(items)))
    print("AI OS 用户态 CPython 示例")

if __name__ == "__main__":
    banner("AI OS", ["CPython", "x86_64-ai-elf", "中文", "English"])
    print("2 ** 10 =", 2 ** 10)
