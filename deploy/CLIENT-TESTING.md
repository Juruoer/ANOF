# 在本机运行测试服务器

## 安装

在准备好编译依赖的 Linux 机器上，从 ANOF 源码根目录执行以下命令。先选择一个新的安装目录，并保留同一个终端中的变量。

```sh
runtime=$(mktemp -d /tmp/anof-runtime.XXXXXXXX)
./scripts/build.sh --preset release
cmake --install cmake-build-release --prefix "$runtime" --component Runtime
"$runtime/bin/anof" --version
```

如果已有适用于本机的安装目录，将 `runtime` 设为该目录的绝对路径即可。程序在 `bin/`，随附的 SQLite 在 `lib/`，HTTP 接口说明在 `share/anof/api/openapi.yaml`。移动安装目录时保留整个目录结构。

## 创建并启动实例

```sh
instance=$(mktemp -d /tmp/anof-test.XXXXXXXX)
"$runtime/bin/anof" init --root "$instance" --development-http \
  --admin-login admin --admin-display-name Admin --content-budget-bytes 16777216 \
  --private-bytes 16777216 --private-nodes 100 \
  --public-bytes 16777216 --public-nodes 100 \
  --contribution-bytes 16777216 --contribution-nodes 100
"$runtime/bin/anof" serve --root "$instance"
```

初始化会在控制终端提示两次输入测试管理员密码。开发 HTTP 默认监听本机 `127.0.0.1:8080`。如果端口已占用，在启动前把实例中 `.anof/config.toml` 的 `port` 改为 `0`，再从 `ANOF_READY` 日志读取实际端口。

在另一个终端检查就绪状态；如使用动态端口，替换下面的 8080。

```sh
curl --fail http://127.0.0.1:8080/health/ready
```

就绪时返回 `{"status":"ready"}`。还可以在登录前查看服务提供的功能。

```sh
curl --fail http://127.0.0.1:8080/api/v1/server/info
```

开发 HTTP 下，响应中的 `api_version` 为 `v1`，`capabilities.cookie_login` 为 `false`。只启用明确返回 `true` 的可选功能，忽略未知字段。如果旧服务返回 404，可以继续使用已知的基础操作。遇到 401、403 请检查请求凭据和来源，超时或 5xx 则检查服务状态。即使登录已经失效，能力查询也可能成功。

开发 HTTP 支持在 `POST /api/v1/auth/sessions` 使用 Bearer 模式登录。需要验证 HTTPS 时，按[部署与维护](README.md)配置代理和证书。

## 停止和删除

回到运行服务的终端，按 Ctrl+C，等待进程退出。保留实例目录即可用同一条 `serve` 命令再次启动。

以下操作会永久删除该临时实例中的账户和文件。确认路径是本次创建的测试目录，且服务已经停止后，在原终端执行：

```sh
printf '%s\n' "$instance"
case "$instance" in
  /tmp/anof-test.????????) rm -rI -- "$instance" ;;
esac
```

安装目录可以留作下次测试。若也要清理本次 `mktemp` 创建的安装副本，可执行：

```sh
case "$runtime" in
  /tmp/anof-runtime.????????) rm -rI -- "$runtime" ;;
esac
```
