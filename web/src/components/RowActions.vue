<script setup lang="ts">
import { ElButton, ElDropdown, ElDropdownMenu, ElDropdownItem, ElTooltip } from 'element-plus';
import { ArrowDown } from '@element-plus/icons-vue';
import { protectedAction } from './protected.ts';
import type { RowAction } from './table.ts';
import { notify } from './notifications.ts';
import 'element-plus/es/components/dropdown/style/css';
import 'element-plus/es/components/dropdown-menu/style/css';
import 'element-plus/es/components/dropdown-item/style/css';
const props = defineProps<{
    actions: (HTMLElement | RowAction)[];
}>();
function activate(index: number) {
    const action = props.actions[index];
    if (!action)
        return;
    protectedAction(() => {
        if (action instanceof HTMLElement) {
            if (action instanceof HTMLButtonElement && action.disabled)
                return;
            action.click();
            return;
        }
        if (action.disabled)
            return;
        if (action.href) {
            const anchor = document.createElement('a');
            anchor.href = action.href;
            document.body.append(anchor);
            anchor.click();
            anchor.remove();
            notify('下载请求已交给浏览器。');
        }
        else
            action.run?.();
    });
}
const disabled = (a: HTMLElement | RowAction) => a instanceof HTMLElement ? a instanceof HTMLButtonElement && a.disabled : !!a.disabled;
const reason = (a: HTMLElement | RowAction) => a instanceof HTMLElement ? a.title : a.reason;
const label = (a: HTMLElement | RowAction) => a instanceof HTMLElement ? a.textContent : a.label;
</script>
<template>
  <div v-if="actions.length" class="row-actions">
    <ElTooltip :disabled="!disabled(actions[0]!)||!reason(actions[0]!)" :content="reason(actions[0]!)??''">
      <span>
        <ElButton :disabled="disabled(actions[0]!)" @click="activate(0)">{{label(actions[0]!)}}</ElButton>
      </span>
    </ElTooltip>
    <ElDropdown v-if="actions.length>1" trigger="click" teleported @command="activate">
      <ElButton class="el-dropdown__caret-button" :icon="ArrowDown" aria-label="更多操作" />
      <template #dropdown>
        <ElDropdownMenu>
          <ElDropdownItem v-for="(action,index) in actions.slice(1)" :key="index" :command="index+1" :disabled="disabled(action)" :title="reason(action)">{{label(action)}}</ElDropdownItem>
        </ElDropdownMenu>
      </template>
    </ElDropdown>
  </div>
</template>
<style scoped>.row-actions{display:flex;align-items:center;gap:0}.row-actions :deep(.el-button){margin:0}.row-actions :deep(.el-dropdown__caret-button){padding:8px}</style>
