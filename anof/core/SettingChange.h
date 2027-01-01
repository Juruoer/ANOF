// 为各类设置变更保留同一事务内的两份值。
#pragma once
namespace anof {
/// 在写入时固化变更前后的设置，避免按当前配置重建历史。
template <class Value>
struct SettingChange {
    Value before;
    Value after;
};

}  // namespace anof
