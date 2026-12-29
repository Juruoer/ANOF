# 展示查询与删除路径

Browse 适配器把应用的类型化排序映射为 SQLite 查询。恢复目录时，历史路径、节点、额度和审计共用一个事务。[上传历史删除](CONTRACTS.md#删除上传历史)通过 `uploads()` 完成，[邀请删除](CONTRACTS.md#邀请历史与审计)通过 `invites()` 完成。

## 工厂与生命周期

[openSqliteBrowseMetadataStore](SqliteMetadataStore.h) 只打开经过完整 schema 和已引导状态校验的目标数据库，不创建实例或升级旧库。它返回 BrowseMetadataStore：

- beginBrowseRead() 返回 BrowseReadSnapshot，提供 listings() 和 trashPaths()，以及继承的身份、节点、额度等只读视图。
- beginBrowseWrite() 返回 BrowseTransaction，通过 `trashPaths()` 写入历史路径，继承 Drive 事务的树操作、计量与审计能力。
- 所有视图共享 Store 的单活动事务标记。Store 必须比快照／事务长寿，均只在所属元数据线程使用。只读视图的动态类型不提供写仓储。
- 写操作失败会使事务不可提交；析构回滚。提交结果未知继续由原有 SQLite 事务实现传播，不解释成回滚成功。

## 排序与预算

[SqliteListingReader](SqliteListingReader.h) 支持 children、search、trash、users、invites、uploads 六类列表。字段和方向只来自共享枚举白名单。授权限制先于 seek 和分页：私有空间只对所有者可见，公共回收站中的成员只看唯一创建者为自己的条目，用户与邀请列表要求管理员，上传历史限定当前所有者。

查询在 SQL 中排序，最后始终追加 ID 升序。名称使用二进制比较；目录无大小按正无穷排序；空撤销时间、非 COMPLETED 上传的完成时间始终在最后。角色、用户状态、邀请状态和上传状态使用共享契约的显式等级。上传在候选计数、排序和取页前排除已有删除证据的记录。邀请列表只读取元信息。邀请过期判定只使用调用方传入的固定 asOf，不读取本机时间，也不改写返回的原始状态或错误。

候选集在 SQL 中有界计数，搜索在计数之后进行字面名称匹配，seek 不能绕过候选预算。VM 指令和时间预算由作用域内 progress handler 检查，每条退出路径移除 handler。超预算返回 QueryLimitExceeded，不会返回部分排序结果。每页最多解码 limit 项，多读一项仅用于判断 next；没有全量加载后在 C++ 排序。

名称、创建／更新时间和上传名称／大小具有相应索引。派生等级、空值和部分降序组合仍可能使用临时排序，受同一预算约束。上传按 ID 的内部读取保留待清理残行，业务列表与按创建键查询排除这些残行。路径解析、响应字节预算和游标编码由应用及 transport 完成。

## 历史路径

trash_paths 保存按 trash ID 关联的 JSON 分段数组。路径必须非空、最多 128 段，每段满足共享名称规则，末段必须匹配 originalName。插入后不可更新，删除条目时级联删除。提交前校验每个条目都有路径；读取缺失或损坏路径返回 IntegrityError，不会根据当前父目录补造历史。

activeChild() 返回活动直接子节点，包括文件，供应用识别恢复路径阻挡。应用负责从空间根逐段查找／补建祖先，并把路径、目录、父 revision、计量、树恢复、条目删除及审计放在一个 BrowseTransaction 内。适配器不调用各自提交的 CreateDirectory 用例。

## 格式与维护边界

[统一建库入口](SqliteSchema.h)使用[当前完整 DDL](CONTRACTS.md#打开连接与校验结构)。`verifySqliteSchema` 校验定义、约束和从属证据。提交前 `verifySqliteBrowseEvidence` 检查回收站条目与路径的对应关系。完整校验还会核对上传删除证据与待清理残行的归属、创建键、状态和时间。无残行的独立防重证据合法。

整库快照保留历史路径和上传删除证据。[产品备份规范化](MAINTENANCE.md#导出规范化与恢复准备)保留回收站和历史路径，清除上传及其防重证据。

## 局部验证

[SqliteBrowse_unittest](tests/SqliteBrowse_unittest.cc) 使用当前格式的独立临时数据库，验证六类列表双向分页、重复键与空值、固定邀请时间、权限和预算、删除证据与清理、WAL 提交故障、快照、路径不可变及恢复后的级联删除。数据库副本测试验证 SQLite 复制后的证据，不等价于完整备份／恢复验收。

既有 Drive、Transfer、身份、额度、fault-VFS、初始化和离线维护测试继续保留。模块测试不能替代根侧的完整路径恢复用例、HTTP 响应预算或实例格式切换验收。
