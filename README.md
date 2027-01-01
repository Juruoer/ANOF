# ANOF

ANOF（ANOF is Not Only a Folder）是一个运行在 Linux 上的个人和家庭云盘。你可以把它部署在自己的服务器上，通过 HTTP API 管理文件。

当前版本为 **0.3.4**。各版本变化见 [更新记录](CHANGELOG.md)。

所有 `0.x.x` 版本均为非正式版，不保证兼容已有版本，也不保证后续版本兼容当前版本。接口、配置和数据格式可能变化，更新前请查看对应的版本说明并备份数据；旧实例不一定能直接用于新版本。

**如果你在使用 0.3.3**，请勿直接替换程序。新版无法打开格式 14 的实例或恢复相应的备份。请保留原程序和数据，按[数据格式说明](deploy/RELEASE.md#数据格式)另建实例。

## 功能

- 可以[查看自己的登录会话](deploy/README.md#管理登录会话)，辨认登录来源，退出指定会话，或只保留当前登录。遇到可疑登录时，可以查阅[账户安全记录](deploy/README.md#查看安全记录和管理操作)。
- 管理员可以查看管理操作记录和[实例存储明细](deploy/README.md#查看存储明细)，也可以[邀请成员](deploy/README.md#邀请成员)注册，回看邀请码，单独或批量撤销邀请、删除记录。
- 可以用[只读链接](deploy/README.md#分享文件和目录)分享私有空间中的文件或目录，设置有效期和可选密码，随时撤销。访客无需注册即可查看，登录后还能[保存副本](deploy/README.md#保存分享副本)。
- 可以[在线预览](deploy/README.md#在线预览)文本、图片、音频和视频。预览和下载共用带宽和并发名额。
- 管理员可以设置[新成员的默认额度](deploy/README.md#设置新成员的默认额度)，也可以单独调整已有成员的额度。普通成员可以[永久注销账户](deploy/README.md#永久注销账户)，管理员也可以代办。
- 可以同时上传多个文件，中断后从已确认的位置继续。如果上传期间出现同名文件，可以改名完成，无需重传。下载支持 HTTP Range。上传和下载各有独立的并发数和带宽限制，管理员也可以为个别成员调整这些设置。
- 创建目录、移动和重命名文件、复制文件或整个目录，以及按名称搜索。
- 可以一次移动多个文件或目录，也可以批量移入回收站、恢复或永久删除。每个选中项都有自己的处理结果。
- 管理员可以批量禁用成员、撤销邀请或代办注销，按状态查看注销进度。服务器上的运维命令提供数据检查、备份与恢复。

新建实例时可以选择[加密文件内容](deploy/README.md#选择文件内容的存储方式)。文件保存在服务器本地，账户、目录和文件名等元数据由 SQLite 管理。HTTP 服务使用 [muduox](third_party/muduox/README.md)。

## 获取源码

ANOF 通过源码安装。克隆时请同时获取 muduox 子模块：

```sh
git clone --recurse-submodules https://github.com/Juruoer/ANOF.git
cd ANOF
```

如果已经克隆过仓库，或刚切换了 ANOF 的版本，在项目根目录执行：

```sh
git submodule update --init --recursive
```

这样会取得 ANOF 对应的 muduox 版本。GitHub 自动生成的源码 ZIP 不包含子模块，建议使用 Git 克隆。

## 编译与使用

准备好 [编译依赖](BUILDING.md#准备依赖) 后，在项目根目录运行：

```sh
./scripts/build.sh --preset release
```

生成的 `cmake-build-release/apps/anof/anof` 提供前台服务和本地维护命令。安装步骤见[编译和安装](BUILDING.md)。

接下来按 [部署说明](deploy/README.md) 创建实例，配置 HTTPS 并启动服务。日常使用可查阅：

- [HTTP API](api/openapi.yaml) 和[本机测试服务器](deploy/CLIENT-TESTING.md)
- [命令行用法](apps/anof/README.md)
- [备份与恢复](deploy/README.md#备份与恢复)

如果要了解或修改代码，可以从 [领域模型](anof/domain/README.md)、[应用用例](anof/application/README.md)和[运行时](anof/runtime/README.md) 开始。测试方法见 [测试说明](tests/README.md)。

## 查看版本

在服务器上执行：

```sh
anof --version
anof serve --version
```

两条命令都显示本机程序版本，不需要实例目录，也不会启动服务。查看远程服务器的版本时，请在服务器上运行其实际部署的程序。

## 参与项目

问题反馈、文档修改和代码贡献见 [贡献说明](CONTRIBUTING.md)。安全问题同样通过 Issues 提交，报告内容请参考 [安全报告说明](SECURITY.md)。

## 许可证

ANOF 使用 [BSD-3-Clause](LICENSE) 许可证。

Copyright (c) 2026, Juruoer and ANOF contributors.

第三方组件使用各自的许可证，见 [muduox License](third_party/muduox/License) 和 [依赖与许可证](deploy/DEPENDENCIES.md)。
