<script setup lang="ts">
import { onBeforeUnmount, reactive, ref, shallowRef, nextTick } from 'vue';
import type { IdentityStore } from './store.ts';
import { ElButton } from '../components/components.ts';
import AccountField from './AccountField.vue';
import { describeFailure } from '../api/errors.ts';
import { navigate } from '../router.ts';
import { registrationErrors, requirements } from './validation.ts';
import { validateDisplayName, validatePassword, validateLogin } from './protocol.ts';
const { store, route, showError } = defineProps<{
    store: IdentityStore;
    route: 'login' | 'register' | 'account' | 'password';
    showError: (message: string) => void;
}>();
const state = shallowRef(store.state), busy = ref(false), errors = ref<string[]>([]), errorBox = ref<HTMLElement>();
const values = reactive({ login: '', display_name: store.state.user?.display_name ?? '', password: '', invite_token: '', current_password: '', new_password: '', confirm_password: '' });
const unsubscribe = store.subscribe(() => { state.value = store.state; });
const clear = () => { for (const key of ['password', 'invite_token', 'current_password', 'new_password', 'confirm_password'] as const)
    values[key] = ''; };
onBeforeUnmount(() => { unsubscribe(); clear(); });
const submit = async (event: Event) => {
    event.preventDefault();
    if (busy.value || state.value.busy || state.value.verification !== 'verified')
        return;
    errors.value = [];
    if (route === 'register')
        errors.value = registrationErrors({ login: values.login!, display_name: values.display_name!, password: values.password!, invite_token: values.invite_token! });
    if (route === 'register' && values.password !== values.confirm_password)
        errors.value.push('两次密码不一致。');
    if (route === 'login') {
        try {
            validateLogin(values.login!);
            validatePassword(values.password!);
        }
        catch {
            errors.value = ['用户名或密码错误。'];
        }
    }
    else if (route === 'password') {
        for (const key of ['current_password', 'new_password'] as const)
            try {
                validatePassword(values[key]!);
            }
            catch {
                errors.value.push(`${key === 'current_password' ? '当前密码' : '新密码'}：${requirements.password}`);
            }
        if (values.new_password !== values.confirm_password)
            errors.value.push('两次新密码不一致。');
    }
    else if (route === 'account')
        try {
            validateDisplayName(values.display_name!);
        }
        catch {
            errors.value.push(requirements.display_name);
        }
    if (errors.value.length) {
        await nextTick();
        errorBox.value?.focus();
        return;
    }
    busy.value = true;
    // 只捕获本次请求需要的值，提交后立即清空页面密码。
    const submitted = { ...values };
    clear();
    try {
        if (route === 'login') {
            await store.login(submitted.login!, submitted.password!);
            if (store.state.phase === 'authenticated')
                navigate('files');
        }
        else if (route === 'register') {
            await store.register(submitted.login!, submitted.display_name!, submitted.password!, submitted.invite_token!);
            if (store.state.notice.startsWith('注册成功'))
                navigate('login');
        }
        else if (route === 'password') {
            await store.changePassword(submitted.current_password!, submitted.new_password!);
            navigate('login');
        }
        else {
            await store.updateName(submitted.display_name!);
            if (store.state.verification === 'verified' && store.state.user)
                values.display_name = store.state.user.display_name;
        }
    }
    catch (error) {
        showError(describeFailure(error));
    }
    finally {
        for (const key of Object.keys(submitted) as (keyof typeof submitted)[])
            submitted[key] = '';
        clear();
        busy.value = false;
    }
};
const titles = { login: '登录', register: '邀请注册', password: '修改密码', account: '账户资料' };
</script>
<template>
  <div class="account-card">
    <h2>{{ titles[route] }}</h2>
    <p v-if="route==='register'">注册成功后需另行登录。</p>
    <p v-if="route==='password'">成功改密后所有原会话失效，需要重新登录。</p>
    <dl v-if="route==='account'&&state.user" class="account-facts">
      <dt>登录名</dt>
      <dd>{{ state.user.login }}</dd>
      <dt>显示名称</dt>
      <dd>{{ state.user.display_name }}</dd>
      <dt>角色</dt>
      <dd>{{ state.user.role==='administrator'?'管理员':'成员' }}</dd>
    </dl>
    <div v-if="errors.length" ref="errorBox" role="alert" tabindex="-1" class="form-errors">
      <strong>请检查以下内容</strong>
      <ul>
        <li v-for="error in errors" :key="error">{{ error }}</li>
      </ul>
    </div>
    <form method="post" novalidate @submit="submit">
      <AccountField v-if="route==='login'||route==='register'" v-model="values.login" label="登录名" name="login" autocomplete="username" :hint="route==='register'?requirements.login:''" v-bind="route==='register'?{limit:32}:{}" />
      <template v-if="route==='register'">
        <AccountField v-model="values.display_name" label="显示名称" name="display_name" :limit="128" />
        <AccountField v-model="values.invite_token" label="邀请码" name="invite_token" secret :hint="requirements.invite_token" />
      </template>
      <AccountField v-if="route==='login'" v-model="values.password" label="密码" name="password" secret autocomplete="current-password" />
      <template v-else-if="route==='register'">
        <AccountField v-model="values.password" label="密码" name="password" secret :hint="requirements.password" autocomplete="new-password" />
        <AccountField v-model="values.confirm_password" label="确认密码" name="confirm_password" secret autocomplete="new-password" />
      </template>
      <template v-else-if="route==='password'">
        <AccountField v-model="values.current_password" label="当前密码" name="current_password" secret autocomplete="current-password" />
        <AccountField v-model="values.new_password" label="新密码" name="new_password" secret :hint="requirements.password" autocomplete="new-password" />
        <AccountField v-model="values.confirm_password" label="确认新密码" name="confirm_password" secret autocomplete="new-password" />
      </template>
      <AccountField v-else v-model="values.display_name" label="新的显示名称" name="display_name" :hint="requirements.display_name" />
      <ElButton type="primary" native-type="submit" :disabled="busy||state.busy">{{ route==='password'?'确认修改密码':route==='account'?'保存显示名称':route==='register'?'注册':'登录' }}</ElButton>
    </form>
    <p v-if="route==='register'" class="form-footer">
      已有账户？
      <a href="#/login">点击登录</a>
    </p>
    <p v-if="route==='login'" class="form-footer">
      还没有账户？
      <a href="#/register">创建账户</a>
    </p>
  </div>
</template>
