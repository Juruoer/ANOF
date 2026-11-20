<script setup lang="ts">
import { ElBreadcrumb, ElBreadcrumbItem, ElButton } from 'element-plus';
import type { PickerState } from './picker.ts';
import type { Space } from './protocol.ts';
import 'element-plus/es/components/breadcrumb/style/css';
import 'element-plus/es/components/breadcrumb-item/style/css';
defineProps<{
    state: PickerState;
    spaces: Space[];
}>();
const emit = defineEmits<{
    open: [
        id: string,
        cursor?: string
    ];
    spaces: [
    ];
}>();
</script>
<template>
  <fieldset>
    <legend>选择目标目录</legend>
    <div v-if="state.kind==='spaces'" class="dialog-actions">
      <ElButton v-for="space in spaces" :key="space.id" @click="emit('open',space.root_node_id)">{{ space.kind==='private'?'目标：我的空间':'目标：公共空间' }}</ElButton>
    </div>
    <p v-else-if="state.kind==='loading'">正在读取目标目录…</p>
    <template v-else-if="state.kind==='error'">
      <p>{{ state.message }}</p>
      <ElButton @click="emit('spaces')">重新选择目标空间</ElButton>
    </template>
    <template v-else>
      <ElBreadcrumb separator="/" aria-label="当前目标路径">
        <ElBreadcrumbItem v-for="node in state.ancestors" :key="node.id">
          <ElButton text @click="emit('open',node.id)">{{ node.name||(spaces.find(s=>s.id===node.space_id)?.kind==='private'?'我的空间':'公共空间') }}</ElButton>
        </ElBreadcrumbItem>
      </ElBreadcrumb>
      <div class="destination-heading">
        <span>进入子目录：</span>
        <ElButton text @click="emit('spaces')">返回目标空间选择</ElButton>
      </div>
      <ul class="destination-list">
        <li v-for="node in state.children" :key="node.id">
          <ElButton text :title="node.name" @click="emit('open',node.id)">{{ node.name }}</ElButton>
        </li>
        <li v-if="!state.children.length">本页没有子目录。</li>
      </ul>
      <ElButton v-if="state.cursor" @click="emit('open',state.parent.id)">目标列表首页</ElButton>
      <ElButton v-if="state.next" @click="emit('open',state.parent.id,state.next)">目标列表下一页</ElButton>
    </template>
  </fieldset>
</template>
<style scoped>
.destination-heading{display:flex;justify-content:space-between;align-items:center;margin-top:12px}
.destination-list{border:1px solid var(--anof-light-line-color);padding:8px;min-height:70px}
</style>
