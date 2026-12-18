# 展示查询、历史隐藏与删除路径

Browse 适配器把应用的类型化排序和历史操作映射为 SQLite 查询。它与既有身份、节点、额度、上传和树操作共用连接，避免恢复目录或隐藏上传时拆成多个提交。

例如隐藏上传时，应用在 beginBrowseWrite() 返回的事务中鉴权，调用 uploadHistory().visibility() 识别首次隐藏，再调用 hide() 和 browseAudit().append()，最后提交。重复隐藏返回首次时间，应用不重复追加审计。取消请求、HTTP 完成或提交未知均不能替代查询确认。

## 工厂与生命周期

[openSqliteBrowseMetadataStore](SqliteMetadataStore.h) 只打开经过完整 schema 和已引导状态校验的目标数据库，不创建实例或升级旧库。它返回 BrowseMetadataStore：

- beginBrowseRead() 返回 BrowseReadSnapshot，提供 listings()、uploadHistory() 和 trashPaths()，以及继承的身份、节点、额度等只读视图。
- beginBrowseWrite() 返回 BrowseTransaction，提供隐藏、路径和审计仓储，并保留目录插入、父 revision、额度、used/reserved 和树操作。
- 所有视图共享 Store 的单活动事务标记。Store 必须比快照／事务长寿，均只在所属元数据线程使用。只读视图的动态类型不提供写仓储。
- 写操作失败会使事务不可提交；析构回滚。提交结果未知继续由原有 SQLite 事务实现传播，不解释成回滚成功。

## 排序与预算

[SqliteListingReader](SqliteListingReader.h) 支持 children、search、trash、users、invites、uploads 六类列表。字段和方向只来自共享枚举白名单。授权限制先于 seek 和分页：私有空间只对所有者可见，公共回收站中的成员只看唯一创建者为自己的条目，用户与邀请列表要求管理员，上传历史限定当前所有者。

查询在 SQL 中排序，最后始终追加 ID 升序。名称使用二进制比较；目录无大小按正无穷排序；空撤销时间、非 COMPLETED 上传的完成时间始终在最后。角色、用户状态、邀请状态和上传状态使用共享契约的显式等级。邀请在候选计数、排序、游标和取页之前排除隐藏记录。创建时间索引仅覆盖可见项，列表只读取元信息。邀请过期判定只使用调用方传入的固定 asOf，不读取本机时间，也不改写返回的原始状态或错误。

候选集在 SQL 中有界计数，搜索在计数之后进行字面名称匹配，seek 不能绕过候选预算。VM 指令和时间预算由作用域内 progress handler 检查，每条退出路径移除 handler。超预算返回 QueryLimitExceeded，不会返回部分排序结果。每页最多解码 limit 项，多读一项仅用于判断 next；没有全量加载后在 C++ 排序。

名称、创建／更新时间和上传名称／大小具有相应索引。派生等级、空值和部分降序组合仍可能使用临时排序，受同一预算约束。上传维护扫描、按上传 ID 或 client-upload-ID 查找不受上传历史隐藏过滤。邀请按 ID 的普通查询也排除隐藏行，只有[邀请历史读取](CONTRACTS.md#邀请历史与审计)能区分已隐藏和不存在。路径解析、响应字节预算和游标编码由应用及 transport 完成。

## 隐藏证据与历史路径

upload_history_visibility 只保存 upload ID 和首次隐藏时间。缺省行表示可见。隐藏复核所有权、终态及时间不早于 terminalAt；READY 即使带错误也不能隐藏。它不改变 generation、terminalAt、创建键、保留数量、额度、内容或 cleanupPending。正常清理上传时从属行级联删除；上传仓储只清理已到 `forget_after` 且无待清理责任的终态记录。

trash_paths 保存按 trash ID 关联的 JSON 分段数组。路径必须非空、最多 128 段，每段满足共享名称规则，末段必须匹配 originalName。插入后不可更新，删除条目时级联删除。提交前校验每个条目都有路径；读取缺失或损坏路径返回 IntegrityError，不会根据当前父目录补造历史。

activeChild() 返回活动直接子节点，包括文件，供应用识别恢复路径阻挡。应用负责从空间根逐段查找／补建祖先，并把路径、目录、父 revision、计量、树恢复、条目删除及审计放在一个 BrowseTransaction 内。适配器不调用各自提交的 CreateDirectory 用例。

## 格式与维护边界

[createSqliteSchema](SqliteSchema.h) 是统一的当前 schema 11 建库入口，不发布 format 标记。完整 DDL 由 [基础结构](schema/current.sql)、[Browse 数据定义](schema/browse.sql) 和 [账户注销数据定义](schema/deletion.sql) 共同生成；不提供旧格式的增量升级。`verifySqliteSchema` 统一检查定义、约束及从属证据；事务提交通过 `verifySqliteBrowseEvidence` 检查历史路径和隐藏证据。

SQLite 适配器要求 schema 与 instance format 均为 11，初始化共享常量必须与此一致。旧实例、未来版本、损坏定义及缺失证据明确拒绝，不自动重建。应用移入回收站时必须在同一事务保存历史路径，否则提交失败。Browse 工厂和普通 Store 工厂使用相同当前格式门禁。

元数据快照按整个数据库复制，两个从属集合和隐藏审计随之保存。检查报告和备份清单校验使用共享初始化常量；备份容器版本仍为 1。历史路径缺失、隐藏记录孤立或状态／时间损坏只报完整性错误，不自动修复。原始上传目标和最后确认目标仍由既有上传记录分别保存。

## 局部验证

[SqliteBrowse_unittest](tests/SqliteBrowse_unittest.cc) 使用独立临时 schema 11 数据库，验证六类列表双向分页、重复键与空值、固定邀请时间、权限和预算、隐藏幂等与清理、WAL 提交故障、快照、路径不可变及恢复后的级联删除。数据库副本测试验证 SQLite 复制后的证据，不等价于完整备份／恢复验收。

既有 Drive、Transfer、身份、额度、fault-VFS、初始化和离线维护测试继续保留。模块测试不能替代根侧的完整路径恢复用例、HTTP 响应预算或实例格式切换验收。
