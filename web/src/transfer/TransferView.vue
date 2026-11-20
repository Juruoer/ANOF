<script setup lang="ts">
import { triggerRef, computed, ref, shallowRef, onMounted, onBeforeUnmount } from 'vue';
import { ElButton, ElDialog } from 'element-plus';
import DataTable from '../components/DataTable.vue';
import OperationDialog from '../components/OperationDialog.vue';
import type { Operation } from '../components/OperationDialog.vue';
import UploadForm from './UploadForm.vue';
import { dateText } from '../components/table.ts';
import type { TableOptions, RowAction } from '../components/table.ts';
import { formatBytes } from '../components/quantity.ts';
import { notify } from '../components/notifications.ts';
import { ApiError, describeFailure } from '../api/errors.ts';
import type { Sort } from '../api/pagination.ts';
import type { DriveApi } from '../drive/api.ts';
import type { Node } from '../drive/protocol.ts';
import type { TransferStore, Progress } from './store.ts';
import type { Upload, RecordValue } from './protocol.ts';
import { terminal } from './protocol.ts';
const props = defineProps<{
    store: TransferStore;
    drive: DriveApi;
    uploadPage?: boolean;
}>();
const rows = shallowRef<Upload[]>([]), local = shallowRef<RecordValue[]>([]), revision = ref(0), error = ref(''), next = ref<string | null>(null), sort = ref<Sort>({ by: 'created_at', order: 'desc' }), cursors = ref<(string | undefined)[]>([undefined]);
const operation = shallowRef<Operation | null>(null), repeat = shallowRef<Upload | null>(null), repeatTarget = shallowRef<Node>(), resumeRecord = shallowRef<RecordValue | null>(null), file = shallowRef<File | null>(null), working = ref(false);
const foreign = shallowRef(new Set<string>());
const supported = Boolean(navigator.locks);
let alive = true, epoch = 0, lastRevision = -1, snapshot = '', loading = false, again = false;
const controller = new AbortController();
const store = shallowRef(props.store);
async function load() { if (loading) {
    again = true;
    return;
} loading = true; const token = ++epoch; try {
    let records: RecordValue[];
    try {
        records = await props.store.records.list(props.store.api.binding);
    }
    catch {
        throw Error('本地恢复记录不可用或损坏；不会清空或创建替代上传。');
    }
    const page = await props.store.api.list(cursors.value.at(-1), controller.signal, undefined, sort.value);
    const owners = await props.store.foreignOwners(records.map(r => r.client_upload_id));
    if (!alive || token !== epoch)
        return;
    local.value = records;
    foreign.value = owners;
    if (!props.uploadPage && props.store.requestFileFor) {
        const requested = props.store.requestFileFor;
        props.store.requestFileFor = null;
        void perform(() => continueUpload(requested));
    }
    const value = JSON.stringify(page);
    if (snapshot !== value) {
        snapshot = value;
        rows.value = page.items;
        next.value = page.next_cursor;
    }
    error.value = '';
}
catch (e) {
    if (alive) {
        snapshot = '';
        rows.value = [];
        next.value = null;
        error.value = e instanceof ApiError ? describeFailure(e) : e instanceof Error ? e.message : describeFailure(e);
    }
}
finally {
    loading = false;
    if (again && alive) {
        again = false;
        void load();
    }
} }
const unsubscribe = props.store.subscribe(() => { revision.value++; triggerRef(store); if (lastRevision !== props.store.revision || props.store.requestFileFor && !props.uploadPage) {
    lastRevision = props.store.revision;
    void load();
} });
onMounted(() => { void load(); });
onBeforeUnmount(() => { alive = false; epoch++; controller.abort(); unsubscribe(); file.value = null; });
const item = (u: Upload) => store.value.progress.find(p => p.upload_id === u.id);
function status(u: Upload) { if (u.state === 'COMPLETED')
    return '上传完成'; if (u.state === 'CANCELLED')
    return '已取消'; if (['FAILED', 'EXPIRED'].includes(u.state))
    return '上传失败'; return item(u)?.state ?? '已暂停'; }
async function perform(action: () => Promise<unknown> | void) { try {
    await action();
    if (props.store.notice)
        notify(props.store.notice);
}
catch (e) {
    notify(e instanceof Error ? e.message : describeFailure(e), 'warning');
}
finally {
    if (alive)
        void load();
} }
function confirm(title: string, message: string, label: string, action: () => Promise<unknown>) { operation.value = { title, message, label, action: async () => { operation.value = null; await perform(action); } }; }
async function continueUpload(u: Upload) {
    const current = await props.store.api.get(u.id, controller.signal);
    if (current.state === 'FAILED' || current.state === 'EXPIRED') return reupload(current);
    if (terminal(current.state)) await props.store.observeTerminal(current);
    if (!['OPEN','CREATING'].includes(current.state)) throw Error(`${u.name}：当前状态为 ${current.state}，无法继续上传。`);
    const job = props.store.queue.find(j => j.progress === item(u));
    if (job) return props.store.continueJob(job);
    const record = local.value.find(r => r.client_upload_id === u.client_upload_id);
    if (!record) throw Error('此任务不在当前页面管理，请在原页面操作。');
    if (props.store.retained(record)) return props.store.continueRetained(record);
    resumeRecord.value = record;
    file.value = null;
}
async function retarget(u: Upload) { const r = local.value.find(r => r.client_upload_id === u.client_upload_id); if (!r)
    throw Error('缺少本地创建责任，请在原页面处理。'); const spaces = await props.drive.spaces(controller.signal); if (!alive)
    return; operation.value = { title: '修改完成目标', name: u.name, label: '使用所选目录再次完成', spaces: spaces.filter(s => s.id === u.space_id), action: async (name, target) => { await props.store.retarget(r, target!, name); if (props.store.notice)
        notify(props.store.notice); await load(); } }; }
async function reupload(u: Upload) { const current = await props.store.api.get(u.id, controller.signal); if (!['FAILED', 'EXPIRED'].includes(current.state))
    throw Error(`${u.name}：重新上传需要失败或过期状态，实际为 ${current.state}。`); await props.store.observeTerminal(current); let target: Node | undefined; if (current.target_path.status === 'available') {
    try {
        target = await props.drive.node(current.parent_id, controller.signal);
    }
    catch {
        notify('原目标不可用，请选择新目标或取消重传。', 'warning');
    }
}
else
    notify('原目标不可用，请选择新目标或取消重传。', 'warning'); if (alive) {
    repeatTarget.value = target;
    repeat.value = current;
} }
function actions(u: Upload): RowAction[] {
    if (u.state === 'COMPLETED')
        return [{ label: '下载', href: `/api/v1/nodes/${u.result_node_id}/content`, disabled: !!u.result_deleted_at, reason: '历史文件已删除。' }, { label: '删除记录', run: () => confirm('删除记录', '仅隐藏历史，不删除文件。', '确认删除记录', () => props.store.hideServer(u.id)) }];
    if (u.state === 'CANCELLED')
        return [{ label: '删除记录', run: () => confirm('删除记录', '取消已确认，删除其历史记录。', '确认删除记录', () => props.store.hideServer(u.id)) }];
    if (terminal(u.state))
        return [{ label: '重新上传', run: () => { void perform(() => reupload(u)); } }, { label: '删除记录', run: () => confirm('删除记录', '仅隐藏此历史记录。', '确认删除记录', () => props.store.hideServer(u.id)) }];
    const p = item(u), job = props.store.queue.find(j => j.progress === p), disabled = !supported || foreign.value.has(u.client_upload_id) || (!p && !local.value.some(r => r.client_upload_id === u.client_upload_id)), reason = '无法操作，此任务不在当前页面管理，请在原设备或页面操作。';
    const cancel: RowAction = { label: '取消上传', disabled, reason, run: () => confirm(`取消上传：${u.name}`, '确认取消后隐藏记录；若任务已完成或取消被拒绝，则保留记录。', '确认取消上传', () => p ? props.store.cancelItem(p) : props.store.hideServer(u.id, true)) };
    if (u.state === 'READY' && u.last_error)
        return [{ label: '修改完成目标', disabled, reason, run: () => { void perform(() => retarget(u)); } }, cancel];
    if (status(u) === '正在上传')
        return [{ label: '暂停上传', disabled, reason, run: () => { if (job)
                    props.store.pauseJob(job);
                else
                    props.store.pause(); } }, cancel];
    if (status(u) === '等待上传')
        return [{ label: '优先上传', disabled, reason, run: () => { void perform(() => props.store.prioritize(job!)); } }, { label: '暂停上传', disabled, reason, run: () => { if (job)
                    props.store.pauseJob(job); } }, cancel];
    return [{ label: '继续上传', disabled, reason, run: () => { void perform(() => continueUpload(u)); } }, cancel];
}
const options = computed<TableOptions<Upload>>(() => { void revision.value; return ({ label: '上传历史', rows: rows.value, sort: sort.value, onSort: value => { sort.value = value; cursors.value = [undefined]; snapshot = ''; void load(); }, columns: [{ key: 'name', label: '名称', sortable: true, value: u => u.name }, { key: 'size', label: '大小', sortable: true, value: u => formatBytes(u.length) }, { key: 'status', label: '状态', sortable: true, value: status }, { key: 'path', label: '目标位置', value: u => u.target_path.status === 'available' ? '/' + u.target_path.segments.join('/') : '目标不可用' }, { key: 'created_at', label: '加入时间', sortable: true, value: u => dateText(u.created_at) }, { key: 'completed_at', label: '完成时间', sortable: true, value: u => dateText(u.state === 'COMPLETED' ? u.terminal_at : null) }], actions }); });
function batch(action: 'start' | 'pause' | 'cancel') { const selected = rows.value.map(u => item(u)).filter((p): p is Progress => !!p && !p.terminal && (action === 'start' ? p.state === '已暂停' : action === 'pause' ? ['正在上传', '等待上传'].includes(p.state) : true)); confirm(`全部${action === 'start' ? '开始' : action === 'pause' ? '暂停' : '取消'}`, `仅处理当前页符合条件的 ${selected.length} 个本页任务，其他任务跳过。`, '确认操作', async () => { if (!selected.length) {
    notify('本页没有可操作的任务。');
    return;
} const results = await props.store.batchPage(selected, action); notify(results.map(r => `${r.name}：${r.message}`).join('\n')); }); }
async function resume() { if (!resumeRecord.value || !file.value || working.value)
    return; const r = resumeRecord.value, f = file.value; working.value = true; try {
    await props.store.resume(r, f);
    if (props.store.notice)
        notify(props.store.notice);
    if (props.store.notice) return;
    resumeRecord.value = null;
    file.value = null;
}
finally {
    working.value = false;
    void load();
} }
function choose(event: Event) { file.value = (event.target as HTMLInputElement).files?.[0] ?? null; }
function drop(event: DragEvent) { file.value = event.dataTransfer?.files[0] ?? null; }
const cleanupCandidate = computed(() => {
    if (local.value.length < 64 && !store.value.notice.includes('记录已满')) return undefined;
    return local.value.filter(r => terminal(r.state)).sort((a,b) => a.updated_at.localeCompare(b.updated_at))[0];
});
function clearRecord(r: RecordValue) {
    confirm('删除本地记录', `${r.name}：清除此浏览器的记录，服务器历史和文件将保留。`, '确认删除本地记录', async () => {
        await props.store.forget(r);
        if (props.store.notice) throw Error(props.store.notice);
        notify('本地记录已删除。');
    });
}
</script>
<template>
  <section class="transfers" aria-label="上传管理">
    <h2>{{uploadPage?'上传文件':'上传管理'}}</h2>
    <p v-if="!supported">浏览器不支持 Web Locks，已禁用上传写入和恢复。</p>
    <p role="status">{{error||store.notice}}</p>
    <UploadForm v-if="uploadPage" :drive="drive" :store="store" @done="notify('正在准备文件，服务器接纳后将出现在上传历史。')" @cancel="()=>{}" />
    <template v-else>
      <h3>上传历史</h3>
      <div class="selection-toolbar">
        <ElButton :disabled="!supported" @click="batch('start')">全部开始</ElButton>
        <ElButton :disabled="!supported" @click="batch('pause')">全部暂停</ElButton>
        <ElButton :disabled="!supported" @click="batch('cancel')">全部取消</ElButton>
      </div>
      <DataTable :options="options" />
      <ElButton v-if="cleanupCandidate" :disabled="store.busy||!supported" @click="clearRecord(cleanupCandidate)">释放最早已结束的本地记录名额</ElButton>
      <article v-for="r in local.filter(r => !r.upload_id && !rows.some(u => u.client_upload_id === r.client_upload_id) && !store.queue.some(j => j.progress.client_upload_id === r.client_upload_id))" :key="r.client_upload_id">
        <span>{{r.name}} · 尚未确认服务器是否接纳</span>
        <ElButton :disabled="store.busy||!supported" @click="perform(()=>store.inspect(r))">核对创建结果</ElButton>
        <ElButton :disabled="store.busy||!supported" @click="clearRecord(r)">仅删除本地记录</ElButton>
      </article>
      <nav aria-label="上传分页">
        <ElButton @click="cursors=[undefined];load()">重新加载首页</ElButton>
        <ElButton v-if="cursors.length>1" @click="cursors.pop();load()">服务器上一页</ElButton>
        <ElButton v-if="next" @click="cursors.push(next);cursors=cursors.slice(-5);load()">服务器下一页</ElButton>
      </nav>
    </template>
    <OperationDialog v-if="operation" :operation="operation" :drive="drive" @close="operation=null" />
    <ElDialog :model-value="!!repeat" title="重新上传" :close-on-click-modal="false" @close="repeat=null">
      <UploadForm v-if="repeat" :drive="drive" :store="store" v-bind="repeatTarget?{fixed:repeatTarget}:{}" :repeat="repeat" @done="repeat=null" @cancel="repeat=null" />
    </ElDialog>
    <ElDialog :model-value="!!resumeRecord" title="继续上传" :close-on-click-modal="false" @close="resumeRecord=null;file=null">
      <label>
        重新选择原文件
        <input type="file" @change="choose" />
      </label>
      <div class="upload-drop" @dragover.prevent @drop.prevent="drop">拖放原文件到此处</div>
      <p v-if="file">{{file.name}}</p>
      <ElButton :disabled="!file||working" @click="perform(resume)">继续上传</ElButton>
      <ElButton :disabled="working" @click="resumeRecord=null;file=null">取消</ElButton>
    </ElDialog>
  </section>
</template>
