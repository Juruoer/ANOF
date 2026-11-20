<script setup lang="ts">
import { triggerRef, computed, ref, shallowRef, watch, onBeforeUnmount } from 'vue';
import { ElButton, ElProgress, ElTooltip } from 'element-plus';
import { ArrowDown, ArrowUp, Close, VideoPause, VideoPlay, Top, Upload } from '@element-plus/icons-vue';
import OperationDialog from '../components/OperationDialog.vue';
import type { Operation } from '../components/OperationDialog.vue';
import { notify, uploadNotifications } from '../components/notifications.ts';
import { formatBytes, quotaPercent } from '../components/quantity.ts';
import type { TransferStore, Progress } from './store.ts';
const props = defineProps<{
    store: TransferStore | null;
    gated: boolean;
}>();
const revision = ref(0), hidden = ref(false), collapsed = ref(false), operation = shallowRef<Operation | null>(null);
const notices = uploadNotifications();
let unsubscribe = () => { }, outcome = () => { }, previous: unknown;
const current = shallowRef(props.store);
watch(() => props.store, next => { current.value = next; const value = next; unsubscribe(); outcome(); notices.clear(); hidden.value = false; collapsed.value = false; previous = undefined; unsubscribe = value?.subscribe(() => { revision.value++; triggerRef(current); if (previous !== value.progress) {
    hidden.value = false;
    previous = value.progress;
} }) ?? (() => { }); outcome = value?.onOutcome((name, kind) => notices.add(name, kind)) ?? (() => { }); }, { immediate: true });
onBeforeUnmount(() => { unsubscribe(); outcome(); notices.clear(); });
const disabled = computed(() => props.gated || !navigator.locks);
const job = (p: Progress) => current.value?.queue.find(j => j.progress === p);
async function perform(action: () => Promise<unknown> | void) { if (disabled.value)
    return; try {
    await action();
}
catch (e) {
    notify(e instanceof Error ? e.message : '操作未确认，请核对上传记录。', 'warning');
} }
function remove(item: Progress) { if (disabled.value) { notify('当前身份或浏览器状态不允许操作。', 'warning'); return; } if (item.terminal) {
    current.value!.dismiss(item);
    return;
} operation.value = { title: `取消上传：${item.name}`, message: '确认取消后隐藏记录，取消被拒绝则保留记录。', label: '确认取消上传', action: async () => { operation.value = null; await perform(() => current.value!.cancelItem(item)); } }; }
</script>
<template>
  <template v-if="current&&current.progress.length">
    <ElButton v-if="hidden" class="upload-panel-reopen" :icon="Upload" aria-label="显示上传面板" @click="hidden=false" />
    <aside v-else class="upload-panel" aria-label="上传悬浮面板">
      <header>
        <span>上传进度 {{current.progress.filter(p=>p.state==='上传完成').length}}/{{current.progress.length}}</span>
        <div class="panel-header-actions">
          <ElButton text :icon="collapsed?ArrowUp:ArrowDown" :aria-label="collapsed?'展开上传进度':'收起上传进度'" :aria-expanded="!collapsed" aria-controls="upload-panel-details" @click="collapsed=!collapsed" />
          <ElButton text :icon="Close" class="panel-close" aria-label="关闭上传面板" @click="hidden=true" />
        </div>
      </header>
      <div v-if="!collapsed" id="upload-panel-details" class="upload-panel-details">
        <ul>
          <li v-for="(item,index) in current.progress" :key="item.client_upload_id??index">
            <strong :title="`${item.name} · ${item.state}`">{{item.name}}</strong>
            <ElProgress :percentage="quotaPercent(item.confirmed,item.size)" :show-text="false" :aria-label="`${item.name} 确认字节进度`" />
            <span class="upload-bytes" :title="item.state">{{formatBytes(item.confirmed)}} / {{formatBytes(item.size)}}</span>
            <div class="upload-item-actions">
              <ElTooltip v-if="!item.terminal&&['正在准备','正在上传','等待上传'].includes(item.state)" content="暂停上传">
                <ElButton text :icon="VideoPause" :disabled="disabled" :aria-label="`暂停：${item.name}`" @click="job(item)?current.pauseJob(job(item)!):current.pause()" />
              </ElTooltip>
              <ElTooltip v-if="!item.terminal&&item.state==='已暂停'" content="继续上传">
                <ElButton text :icon="VideoPlay" :disabled="disabled" :aria-label="`继续：${item.name}`" @click="perform(()=>current!.continueFromPanel(item))" />
              </ElTooltip>
              <ElTooltip v-if="!item.terminal&&item.state==='等待上传'&&job(item)" content="优先上传">
                <ElButton text :icon="Top" :disabled="disabled" :aria-label="`优先上传：${item.name}`" @click="perform(()=>current!.prioritize(job(item)!))" />
              </ElTooltip>
              <ElTooltip :content="item.terminal?'移出面板':'取消上传'">
                <span>
                  <ElButton text :icon="Close"  :aria-label="`移除：${item.name}`" @click="remove(item)" />
                </span>
              </ElTooltip>
            </div>
          </li>
        </ul>
        <p v-if="current.notice&&!current.busy" role="status">{{current.notice}}</p>
        <div class="upload-panel-actions">
          <a href="#/transfers">打开上传历史</a>
        </div>
      </div>
    </aside>
  </template>
  <OperationDialog v-if="operation" :operation="operation" @close="operation=null" />
</template>
