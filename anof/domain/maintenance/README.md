# 离线维护领域值

检查工具需要描述发现的问题，修复工具需要记录准备修改什么、已经完成到哪一步。这个目录提供这些共同的数据类型，供应用与具体适配器交换维护结果。

[MaintenanceValues.h](MaintenanceValues.h) 定义独立运行/计划/动作/隔离/备份 ID、类型化 finding、报告、修复计划、持久动作证据和备份清单，不包含 SQL、JSON 对象、文件描述符或文件系统操作。

[InstanceFormat.h](../instance/InstanceFormat.h) 统一定义格式号。实例标记和数据库使用格式 13，备份清单使用格式 3，检查报告和修复计划使用格式 2。核对格式后还要核对实例及内容绑定。同样使用加密的两个实例也不能互换修复计划。

## 修复计划与证据

检查未完成或报告截断时，状态为 `incomplete`。即使没有列出问题，也不能据此认定实例健康。

计划只允许七类动作。结构校验会拒绝重复的动作 ID 或隔离目标、超限的计划和缺少完整检查依据的恢复确认。执行前仍要重新取证并比对动作。例如 `TruncateUnconfirmedTail` 需要区分已确认内容和未提交的尾部，不能直接把加密文件截到上传偏移处。

动作进入 `APPLIED` 或 `VERIFIED` 时，必须有持久化证据和对应的前后版本。执行器还要核对实际文件和目录同步结果。

## 备份清单

备份按 BlobId 严格递增地记录对象。[ContentIndexValidator](../../application/ports/ContentMaintenance.h) 逐项核对内容格式和文件长度，分别汇总逻辑大小、存储文件字节数和版本索引字节数，最后与清单比对。明文文件的存储摘要应等于原文摘要。加密文件要分别验证密文副本和解密后的原文。

## 测试

[MaintenanceValues_unittest.cc](tests/MaintenanceValues_unittest.cc) 使用内存值测试报告、计划、异常内容证据、 隔离、备份索引、超预算释放、统计子集、Origin 和配置边界，实际检查和恢复流程见[维护应用](../../application/maintenance/README.md)。
