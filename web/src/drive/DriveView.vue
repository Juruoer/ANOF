<script setup lang="ts">
import { triggerRef, computed, shallowRef, onBeforeUnmount } from 'vue';
import { ElButton, ElBreadcrumb, ElBreadcrumbItem } from 'element-plus';
import DataTable from '../components/DataTable.vue';
import OperationDialog from '../components/OperationDialog.vue';
import type { Operation } from '../components/OperationDialog.vue';
import { notify } from '../components/notifications.ts';
import { dateText } from '../components/table.ts';
import type { TableOptions, RowAction } from '../components/table.ts';
import { formatBytes } from '../components/quantity.ts';
import { ApiError } from '../api/errors.ts';
import { runBatch } from '../api/batch.ts';
import type { DriveStore } from './store.ts';
import { canEdit } from './protocol.ts';
import type { Node, Trash } from './protocol.ts';
const props = defineProps<{
    store: DriveStore;
    upload: (node: Node) => void;
}>();
const revision = shallowRef(0), operation = shallowRef<Operation | null>(null);
const s = shallowRef(props.store);
let previousResults: unknown;
props.store.onChange = () => { revision.value++; triggerRef(s); if (props.store.batchResults.length && previousResults !== props.store.batchResults) {
    previousResults = props.store.batchResults;
    report(props.store.batchResults);
} };
onBeforeUnmount(() => { props.store.onChange = () => { }; });
function report(results: {
    name: string;
    message: string;
}[]) { notify(results.map(r => `${r.name}：${r.message}`).join('\n')); }
const space = computed(() => s.value.spaces.find(space => 'space' in s.value.route && space.id === s.value.route.space));
const busy = computed(() => s.value.loading || s.value.writing);
function confirm(title: string, message: string, label: string, action: () => Promise<unknown>) { operation.value = { title, message, label, action }; }
function edit(node: Node, move = false, copy = false) { operation.value = { title: copy ? '复制文件' : move ? `移动：${node.name}` : `重命名：${node.name}`, name: node.name, label: move || copy ? '提交到所选目录' : '提交', ...(move || copy ? { spaces: copy ? s.value.spaces : [space.value!] } : {}), action: (name, target) => s.value.mutate(() => copy ? s.value.api.copy(node, target!, name) : s.value.api.update(node, name, target ?? undefined), [() => s.value.api.node(node.id)], copy ? '文件已复制。' : move ? '节点已移动。' : '名称已更新。', target ? { kind: 'directory', space: target.space_id, node: target.id } : s.value.route) }; }
function remove(node: Node) { const after = node.id === s.value.directory?.id ? { kind: 'directory' as const, space: node.space_id, node: node.parent_id! } : s.value.route; confirm(`移入回收站：${node.name || '当前目录'}`, '条目及子项将进入回收站，仍占用配额。', '确认移入回收站', () => s.value.mutate(() => s.value.api.remove(node), [() => s.value.api.trashList(node.space_id, undefined, undefined, node.id)], '已移入回收站，仍占用配额。', after)); }
function nodeActions(node: Node): RowAction[] {
    const actions: RowAction[] = node.kind === 'directory' ? [{ label: '打开目录', run: () => { void s.value.go({ kind: 'directory', space: node.space_id, node: node.id }); } }] : [{ label: '下载', href: `/api/v1/nodes/${node.id}/content` }, { label: '复制文件', run: () => edit(node, false, true) }];
    if (s.value.route.kind === 'search' && node.parent_id)
        actions.push({ label: '打开所在目录', run: () => { void s.value.go({ kind: 'directory', space: node.space_id, node: node.parent_id! }); } });
    if (space.value && canEdit(node, space.value, s.value.api.user))
        actions.push({ label: '重命名', run: () => edit(node) }, { label: '移动', run: () => edit(node, true) }, { label: '移入回收站', run: () => remove(node) });
    return actions;
}
const fileOptions = computed<TableOptions<Node>>(() => ({ label: '文件列表', rows: s.value.nodes, sort: s.value.sort, onSort: sort => { void s.value.setSort(sort); }, columns: [
        { key: 'name', label: '名称', sortable: true, value: n => n.name }, { key: 'kind', label: '类型', sortable: true, width: 90, value: n => n.kind === 'file' ? '文件' : '目录' },
        { key: 'size', label: '大小', sortable: true, width: 110, value: n => n.size === undefined ? '—' : formatBytes(n.size) },
        { key: 'created_at', label: '创建时间', sortable: true, width: 175, value: n => dateText(n.created_at) }, { key: 'updated_at', label: '修改时间', sortable: true, width: 175, value: n => dateText(n.updated_at) },
    ], actions: nodeActions, bulk: [
        { label: '移动所选项', run: nodes => { operation.value = { title: '批量移动', message: `依次移动 ${nodes.length} 项，保留各自名称，各项独立生效。`, spaces: [space.value!], label: '确认批量移动', action: (_, target) => s.value.batch(nodes, node => { if (!canEdit(node, space.value!, s.value.api.user))
                    throw new ApiError('rejected', 403, 'FORBIDDEN'); return s.value.api.update(node, node.name, target!); }) }; } },
        { label: '下载所选文件', run: nodes => { const files = nodes.filter(n => n.kind === 'file'); if (!files.length) {
                notify('所选项目没有可下载的文件。', 'warning');
                return;
            } confirm('下载所选文件', `是否下载 ${files.slice(0, 3).map(n => n.name).join('、')}${files.length > 3 ? ' 等' : ''} ${files.length} 个文件？浏览器可能要求允许多个下载。`, '确认下载', async () => { for (const file of files) {
                const a = document.createElement('a');
                a.href = `/api/v1/nodes/${file.id}/content`;
                document.body.append(a);
                a.click();
                a.remove();
            } notify(`已发起 ${files.length} 个文件的下载请求，请在浏览器中查看；若被阻止，可逐个下载。`); }); } },
        { label: '将所选项移入回收站', run: nodes => confirm('批量移入回收站', `将依次处理 ${nodes.length} 项，各项独立生效。`, '确认批量移入回收站', () => s.value.batch(nodes, node => { if (!canEdit(node, space.value!, s.value.api.user))
                throw new ApiError('rejected', 403, 'FORBIDDEN'); return s.value.api.remove(node); })) },
    ] }));
async function trashOperation(item: Trash, purge: boolean) { try {
    return await (purge ? s.value.api.purge(item) : s.value.api.restore(item));
}
catch (error) {
    if (error instanceof ApiError && error.kind === 'unknown') {
        for (const query of [() => s.value.api.trash(item.id, item.space_id), () => s.value.api.node(item.root_node_id)])
            try {
                await query();
            }
            catch { }
    }
    throw error;
} }
function trashBatch(items: Trash[], purge: boolean) { confirm(purge ? '永久删除所选项' : '恢复所选项', `依次处理 ${items.length} 项，各项独立生效。`, purge ? '确认永久删除' : '确认恢复', async () => { let results: {
    name: string;
    message: string;
}[] = []; await s.value.mutate(async () => { results = await runBatch(items, i => i.name, i => trashOperation(i, purge)); }, [], '批量操作已结束。', s.value.route); report(results); }); }
const trashOptions = computed<TableOptions<Trash>>(() => ({ label: '回收站', rows: s.value.trash, sort: s.value.sort, onSort: sort => { void s.value.setSort(sort); }, columns: [
        { key: 'name', label: '名称', sortable: true, value: t => t.name }, { key: 'kind', label: '类型', sortable: true, value: t => t.kind === 'file' ? '文件' : '目录' }, { key: 'size', label: '大小', sortable: true, value: t => formatBytes(t.logical_bytes) },
        { key: 'path', label: '原位置', value: t => '/' + t.original_path_segments.join('/') }, { key: 'deleted_at', label: '删除时间', sortable: true, value: t => dateText(t.deleted_at) }, { key: 'expires_at', label: '到期时间', sortable: true, value: t => dateText(t.expires_at) },
    ], actions: item => [{ label: '恢复到原位置', run: () => confirm(`恢复：${item.name}`, `恢复到 /${item.original_path_segments.join('/')}，缺失目录会占用节点额度。`, '确认恢复', () => s.value.mutate(() => s.value.api.restore(item), [() => s.value.api.trash(item.id, item.space_id), () => s.value.api.node(item.root_node_id)], '条目已恢复。', s.value.route)) }, { label: '永久删除', run: () => confirm(`永久删除：${item.name}`, '此操作不可恢复。', '确认永久删除', () => s.value.mutate(() => s.value.api.purge(item), [() => s.value.api.trash(item.id, item.space_id)], '永久删除已确认。', s.value.route)) }], bulk: [{ label: '恢复所选项', run: items => trashBatch(items, false) }, { label: '永久删除所选项', run: items => trashBatch(items, true) }] }));
function mkdir() { const directory = s.value.directory!; operation.value = { title: '新建目录', name: '', label: '提交', action: name => s.value.mutate(() => s.value.api.mkdir(directory, name), [() => s.value.api.children(directory)], '目录已创建。', s.value.route) }; }
</script>
<template>
  <section class="drive" :aria-busy="busy">
    <h2>文件管理</h2>
    <p role="status">{{s.notice}}</p>
    <p v-if="busy">{{s.writing?'正在处理，请勿重复提交。':'正在读取…'}}</p>
    <template v-else>
      <nav aria-label="文件导航">
        <ElButton @click="s.refresh()">刷新列表</ElButton>
        <ElButton v-if="s.directory?.parent_id" @click="s.go({kind:'directory',space:s.directory.space_id,node:s.directory.parent_id})">上级目录</ElButton>
      </nav>
      <p v-if="s.error">当前内容无法读取。可以刷新或返回空间入口。</p>
      <template v-else-if="s.route.kind==='directory'||s.route.kind==='search'">
        <template v-if="s.directory">
          <ElBreadcrumb aria-label="目录路径">
            <ElBreadcrumbItem v-for="ancestor in s.ancestors" :key="ancestor.id">
              <button @click="s.go({kind:'directory',space:ancestor.space_id,node:ancestor.id})">{{ancestor.name||(space?.kind==='private'?'个人空间':'公共空间')}}</button>
            </ElBreadcrumbItem>
            <ElBreadcrumbItem>{{s.directory.name||(space?.kind==='private'?'个人空间':'公共空间')}}</ElBreadcrumbItem>
          </ElBreadcrumb>
          <div class="directory-actions">
            <strong>当前目录</strong>
            <ElButton @click="upload(s.directory)">上传到当前目录</ElButton>
            <template v-if="space&&canEdit(s.directory,space,s.api.user)">
              <ElButton @click="edit(s.directory)">重命名当前目录</ElButton>
              <ElButton @click="edit(s.directory,true)">移动当前目录</ElButton>
              <ElButton @click="remove(s.directory)">将当前目录移入回收站</ElButton>
            </template>
            <span v-else>{{s.directory.parent_id===null?'空间根目录不能重命名、移动或删除。':'当前目录只读。'}}</span>
            <ElButton @click="mkdir">新建目录</ElButton>
          </div>
        </template>
        <h3 v-else>搜索结果：{{s.route.kind==='search'?s.route.query:''}}</h3>
        <p v-if="!s.nodes.length">没有可显示的文件或目录。</p>
        <DataTable :options="fileOptions" />
      </template>
      <template v-else-if="s.route.kind==='trash'">
        <h3>回收站</h3>
        <p>回收站仍占用配额，永久删除不代表物理空间已回收。</p>
        <p v-if="!s.trash.length">回收站为空。</p>
        <DataTable :options="trashOptions" />
      </template>
      <nav v-if="s.route.kind!=='spaces'" aria-label="列表分页">
        <ElButton @click="s.refresh()">列表首页</ElButton>
        <ElButton :disabled="!s.previous.length" @click="s.previousPage()">上一页</ElButton>
        <ElButton :disabled="!s.next" @click="s.nextPage()">下一页</ElButton>
        <span>每页最多 100 项</span>
      </nav>
    </template>
    <OperationDialog v-if="operation" :operation="operation" :drive="s.api" @close="operation=null" />
  </section>
</template>
