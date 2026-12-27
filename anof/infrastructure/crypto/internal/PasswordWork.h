// 为口令计算提供可逐次替换的底层函数，隔离失败测试。

#pragma once

#include <anof/infrastructure/crypto/SodiumPasswordPolicy.h>

#include <cstddef>

namespace anof::infrastructure::crypto::detail {
/// 将口令按指定成本写为编码散列的函数。每次调用单独提供，测试替换不影响全局算法。
using HashString = int (*)(char*, const char*, unsigned long long, unsigned long long, std::size_t);
/// 按已校验的参数同步派生定长输出，调用失败须与密码不匹配区分。
using DerivePassword = int (*)(unsigned char*, unsigned long long, const char*, unsigned long long,
                               const unsigned char*, unsigned long long, std::size_t, int);
/// 调用指定编码函数，校验返回的参数和格式后移交结果。
Result<EncodedPasswordHash> hashPasswordWith(const PasswordInput&, const SodiumPasswordPolicy&, HashString);
/// 验证编码预算后才调用派生函数，成功结果为假仅表示不匹配。
Result<bool> verifyPasswordWith(const PasswordInput&, const EncodedPasswordHash&, const SodiumPasswordPolicy&, DerivePassword);
}  // namespace anof::infrastructure::crypto::detail
