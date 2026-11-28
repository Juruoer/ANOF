// 仅供子进程启动前加载的故障注入，不接触真实实例。
extern "C" int sqlite3_libversion_number() { return 3051002; }
