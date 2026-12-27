// 限定连接遇到锁竞争时的等待时间。

#pragma once

namespace anof::infrastructure::sqlite {

/// 每条连接独立使用的锁竞争等待预算。
struct SqliteOptions {
    // 限制为 0～5000 ms；0 表示遇到竞争立即返回。
    int busyTimeoutMs = 100;
};

}  // namespace anof::infrastructure::sqlite
