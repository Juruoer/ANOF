<script setup lang="ts">
import { triggerRef, computed, ref, shallowRef, onBeforeUnmount } from 'vue';
import { ElButton, ElDialog, ElInput } from 'element-plus';
import DataTable from '../components/DataTable.vue';
import OperationDialog from '../components/OperationDialog.vue';
import type { Operation } from '../components/OperationDialog.vue';
import LimitsDialog from './LimitsDialog.vue';
import { dateText } from '../components/table.ts';
import type { TableOptions } from '../components/table.ts';
import { formatBytes } from '../components/quantity.ts';
import { notify } from '../components/notifications.ts';
import { describeFailure } from '../api/errors.ts';
import { BatchSkip, runBatch } from '../api/batch.ts';
import type { User } from '../auth/protocol.ts';
import type { AdminStore } from './store.ts';
import { committedUsage, inputInteger, inviteStatus } from './protocol.ts';
import type { Invite, ManagedQuota } from './protocol.ts';
const props = defineProps<{
    store: AdminStore;
}>();
const revision = ref(0), operation = shallowRef<Operation | null>(null), quota = shallowRef<{
    title: string;
    value: ManagedQuota;
} | null>(null), budget = ref(false), inviting = ref(false), count = ref('1'), seconds = ref('604800'), error = ref(''), secret = ref('');
const s = shallowRef(props.store);
const busy = computed(() => s.value.loading || s.value.writing);
let alive = true;
let readEpoch = 0;
const controller = new AbortController();
props.store.onChange = () => { revision.value++; triggerRef(s); if (!props.store.secretId)
    secret.value = ''; };
function clearSecret() { secret.value = ''; props.store.clearSecret(); }
const hidden = () => { if (document.visibilityState === 'hidden')
    clearSecret(); };
document.addEventListener('visibilitychange', hidden);
window.addEventListener('pagehide', clearSecret);
onBeforeUnmount(() => { alive = false; controller.abort(); readEpoch++; secret.value = ''; document.removeEventListener('visibilitychange', hidden); window.removeEventListener('pagehide', clearSecret); props.store.onChange = () => { }; });
function confirm(title: string, message: string, label: string, action: () => Promise<unknown>) { clearSecret(); operation.value = { title, message, label, action }; }
async function openQuota(user: User, contribution = false) { const epoch = ++readEpoch; try {
    const detail = await s.value.api.user(user.id, controller.signal);
    const space = contribution ? await s.value.api.publicSpace(controller.signal) : detail.private_space_id;
    const value = await s.value.api.quota({ space, user: contribution ? user.id : null }, controller.signal);
    if (alive && epoch === readEpoch)
        quota.value = { title: `${user.login} · ${contribution ? '公共贡献配额' : '私有空间配额'}`, value };
}
catch (e) {
    if (alive)
        notify(describeFailure(e), 'error');
} }
function enabled(user: User) { const target = !user.enabled; confirm(`${target ? '启用' : '禁用'}用户：${user.login}`, target ? '重新启用不会恢复旧会话。' : '禁用将使现有会话失效，不删除文件或返还配额。', `确认${target ? '启用' : '禁用'}用户`, () => s.value.run(async () => { const before = await s.value.api.user(user.id); if (before.user.role === 'administrator')
    throw Error('无法禁用管理员。'); if (before.user.enabled !== user.enabled)
    throw Error(`${user.login}：账户状态已改变，请核对列表。`); await s.value.api.setEnabled(before, target); }, target ? '用户已启用；旧会话不会恢复。' : '用户已禁用，现有会话已失效。')); }
const users = computed<TableOptions<User>>(() => ({ label: '用户列表', rows: s.value.users, sort: s.value.sort, onSort: sort => { void s.value.setSort(sort); }, columns: [{ key: 'login', label: '登录名', sortable: true, value: u => u.login }, { key: 'display_name', label: '显示名称', sortable: true, value: u => u.display_name }, { key: 'role', label: '角色', sortable: true, value: u => u.role === 'administrator' ? '管理员' : '成员' }, { key: 'status', label: '状态', sortable: true, value: u => u.enabled ? '已启用' : '已禁用' }, { key: 'created_at', label: '注册时间', sortable: true, value: u => dateText(u.created_at) }, { key: 'updated_at', label: '更新时间', value: u => dateText(u.updated_at) }], actions: u => [{ label: '私有空间配额', run: () => { void openQuota(u); } }, { label: '公共贡献配额', run: () => { void openQuota(u, true); } }, { label: u.enabled ? '禁用用户' : '启用用户', run: () => enabled(u), disabled: u.role === 'administrator', reason: '无法禁用管理员。' }], bulk: [{ label: '禁用所选用户', run: items => confirm('禁用所选用户', `依次处理 ${items.length} 个账户；管理员不可禁用，各项独立生效。`, '确认禁用用户', async () => { let results: {
                name: string;
                message: string;
            }[] = []; await s.value.run(async () => { results = await runBatch(items, u => u.login, async (u) => { if (u.role === 'administrator')
                throw new BatchSkip('跳过：无法禁用管理员。'); const before = await s.value.api.user(u.id); if (!before.user.enabled)
                throw new BatchSkip('跳过：用户已禁用。'); return s.value.api.setEnabled(before, false); }, () => alive); }, '批量处理结束。'); if (alive)
                notify(results.map(r => `${r.name}：${r.message}`).join('\n')); }) }] }));
const invites = computed<TableOptions<Invite>>(() => ({ label: '邀请列表', rows: s.value.invites, sort: s.value.sort, onSort: sort => { void s.value.setSort(sort); }, columns: [{ key: 'id', label: '邀请', value: i => i.id }, { key: 'status', label: '状态', sortable: true, value: i => inviteStatus(i, s.value.asOf) }, { key: 'used_count', label: '已用次数', sortable: true, value: i => String(i.used_count) }, { key: 'max_uses', label: '最多次数', sortable: true, value: i => String(i.max_uses) }, { key: 'created_at', label: '创建时间', sortable: true, value: i => dateText(i.created_at) }, { key: 'expires_at', label: '到期时间', sortable: true, value: i => dateText(i.expires_at) }, { key: 'revoked_at', label: '撤销时间', sortable: true, value: i => dateText(i.revoked_at) }], actions: i => i.revoked_at ? [] : [{ label: '撤销邀请', run: () => confirm(`撤销邀请 ${i.id}`, '撤销后不能再用于注册。', '确认撤销邀请', () => s.value.run(() => s.value.api.revoke(i.id), '邀请撤销已确认。')) }], bulk: [{ label: '撤销所选邀请', run: items => confirm('批量撤销邀请', '各项独立执行，已经撤销的条目跳过。', '确认撤销邀请', async () => { let results: {
                name: string;
                message: string;
            }[] = []; await s.value.run(async () => { results = await runBatch(items, i => i.id, i => { if (i.revoked_at)
                throw new BatchSkip('跳过：已撤销。'); return s.value.api.revoke(i.id); }, () => alive); }, '批量处理结束。'); if (alive)
                notify(results.map(r => `${r.name}：${r.message}`).join('\n')); }) }] }));
async function createInvite() { try {
    const max = inputInteger(count.value, 10000), expiry = inputInteger(seconds.value, 2592000);
    inviting.value = false;
    await s.value.createInvite(max, expiry);
}
catch (e) {
    error.value = describeFailure(e);
} }
async function saveQuota(values: string[]) { const before = quota.value!.value; await s.value.run(() => s.value.api.setQuota(before, values[0]!, values[1]!), '配额上限已更新。'); quota.value = null; }
const storageFacts = computed(() => { const v = s.value.storage; if (!v)
    return []; return [['内容预算', formatBytes(v.content_budget_bytes)], ['已计费物理内容 P', formatBytes(v.retained_bytes)], ['预留 R', formatBytes(v.reserved_bytes)], ['P + R', formatBytes(committedUsage(v))], ['待回收（P 的子集）', `${formatBytes(v.pending_gc_bytes)} / ${v.pending_gc_objects} 个对象`], ['正在删除（待回收的子集）', `${formatBytes(v.deleting_bytes)} / ${v.deleting_objects} 个对象`], ['隔离（P 的子集）', `${formatBytes(v.quarantined_bytes)} / ${v.quarantined_objects} 个对象`], ['不可用（P 的子集）', `${formatBytes(v.unavailable_bytes)} / ${v.unavailable_objects} 个对象`], ['实例节点', `已用 ${v.used_nodes} / 预留 ${v.reserved_nodes} / 上限 ${v.node_limit}`], ['磁盘采样', v.disk_status === 'AVAILABLE' ? `可用 ${formatBytes(v.free_bytes!)}；安全余量 ${formatBytes(v.safety_margin_bytes!)}；采样于 ${v.sampled_at}` : '暂不可用（不是零剩余空间）']]; });
</script>
<template>
  <section class="admin" :aria-busy="busy">
    <h2>管理员管理</h2>
    <p role="status">{{s.notice}}</p>
    <p v-if="busy">{{s.writing?'正在处理，请勿重复提交。':'正在读取…'}}</p>
    <template v-else>
      <nav aria-label="管理导航">
        <ElButton @click="s.go({kind:'users'})">用户列表</ElButton>
        <ElButton @click="s.go({kind:'invites'})">邀请管理</ElButton>
        <ElButton @click="s.go({kind:'publicQuota'})">公共空间配额</ElButton>
        <ElButton @click="s.go({kind:'storage'})">存储预算</ElButton>
        <ElButton @click="s.refresh()">刷新管理资料</ElButton>
      </nav>
      <aside v-if="s.hasSecret||secret" class="handover">
        <h3>一次性邀请交接</h3>
        <template v-if="secret">
          <label>
            一次性邀请码
            <input :value="secret" readonly autocomplete="off" :spellcheck="false" />
          </label>
          <ElButton @click="clearSecret">已完成交接，清除秘密</ElButton>
        </template>
        <template v-else>
          <p>邀请 ID：{{s.secretId}}</p>
          <p>两分钟、隐藏页面或离开后清除。</p>
          <ElButton @click="secret=s.takeSecret()">显示一次性邀请码</ElButton>
          <ElButton @click="clearSecret">放弃展示并清除</ElButton>
        </template>
      </aside>
      <p v-if="s.error">管理资料读取失败。请刷新或重新选择管理入口。</p>
      <template v-else-if="s.route.kind==='users'">
        <h3>用户列表</h3>
        <p>管理账户和配额不赋予访问其他用户私有文件的权限。</p>
        <DataTable :options="users" />
      </template>
      <template v-else-if="s.route.kind==='invites'">
        <h3>邀请管理</h3>
        <p>列表只含邀请元信息，不能再次取回秘密。撤销不会删除已注册的账户。</p>
        <ElButton @click="inviting=true">创建邀请</ElButton>
        <DataTable :options="invites" />
      </template>
      <template v-else-if="s.quota">
        <h3>公共空间配额</h3>
        <dl>
          <template v-for="[label,value] in [['上限',s.quota.quota.limit],['已用',s.quota.quota.used],['预留',s.quota.quota.reserved]] as const" :key="label">
            <dt>{{label}}</dt>
            <dd>{{formatBytes(value.bytes)}} / {{value.nodes}} 个节点</dd>
          </template>
        </dl>
        <ElButton @click="quota={title:'公共空间配额',value:s.quota}">修改配额</ElButton>
      </template>
      <template v-else-if="s.storage">
        <h3>实例存储预算</h3>
        <dl>
          <template v-for="fact in storageFacts" :key="fact[0]">
            <dt>{{fact[0]}}</dt>
            <dd>{{fact[1]}}</dd>
          </template>
        </dl>
        <p>子集统计不能再加到 P 上，也不代表即时可释放容量。提交时由服务器重新核对。</p>
        <ElButton @click="budget=true">修改内容预算</ElButton>
      </template>
      <nav v-if="s.route.kind==='users'||s.route.kind==='invites'" aria-label="管理分页">
        <ElButton @click="s.refresh()">列表首页</ElButton>
        <ElButton :disabled="!s.previous.length" @click="s.previousPage()">上一页</ElButton>
        <ElButton :disabled="!s.next" @click="s.nextPage()">下一页</ElButton>
        <span>每页最多 100 项</span>
      </nav>
    </template>
    <OperationDialog v-if="operation" :operation="operation" @close="operation=null" />
    <LimitsDialog v-if="quota" :title="quota.title" :quota="quota.value.quota" :fields="[['字节上限',quota.value.quota.limit.bytes],['节点上限',quota.value.quota.limit.nodes]]" :save="saveQuota" @close="quota=null" />
    <LimitsDialog v-if="budget&&s.storage" title="修改内容预算" :fields="[['内容预算（字节）',s.storage.content_budget_bytes]]" :save="async values=>{await s.run(()=>s.api.setStorage(s.storage!,values[0]!), '内容预算已更新。');budget=false;}" @close="budget=false" />
    <ElDialog v-model="inviting" title="创建邀请" :close-on-click-modal="false">
      <form @submit.prevent="createInvite">
        <label>
          最多使用次数（1–10000）
          <ElInput v-model="count" aria-label="最多使用次数（1–10000）" inputmode="numeric" :maxlength="5" />
        </label>
        <label>
          有效期秒数（1–2592000）
          <ElInput v-model="seconds" aria-label="有效期秒数（1–2592000）" inputmode="numeric" :maxlength="7" />
        </label>
        <p v-if="error" role="alert">{{error}}</p>
        <ElButton native-type="submit">创建邀请</ElButton>
      </form>
    </ElDialog>
  </section>
</template>
