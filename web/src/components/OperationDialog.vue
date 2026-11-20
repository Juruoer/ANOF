<script setup lang="ts">
import { ref } from 'vue';
import { ElDialog, ElButton, ElInput } from 'element-plus';
import Picker from '../drive/Picker.vue';
import type { DriveApi } from '../drive/api.ts';
import type { Node, Space } from '../drive/protocol.ts';
import { validateName } from '../drive/protocol.ts';
import { describeFailure } from '../api/errors.ts';
import { notify } from './notifications.ts';
import { protectedAction } from './protected.ts';
export interface Operation {
    title: string;
    message?: string;
    label: string;
    name?: string;
    spaces?: Space[];
    action: (name: string, target: Node | null) => Promise<unknown>;
}
const props = defineProps<{
    operation: Operation;
    drive?: DriveApi;
}>();
const emit = defineEmits<{
    close: [
    ];
}>();
const visible = ref(true), name = ref(props.operation.name ?? ''), target = ref<Node | null>(null), busy = ref(false), error = ref('');
async function submit() {
    if (busy.value)
        return;
    try {
        if (props.operation.name !== undefined)
            validateName(name.value);
        if (props.operation.spaces && !target.value)
            throw Error('请选择目标目录。');
    }
    catch (e) {
        error.value = describeFailure(e);
        return;
    }
    protectedAction(() => {
        busy.value = true;
        const result = props.operation.action(name.value, target.value);
        emit('close');
        void result.catch(cause => notify(describeFailure(cause), 'error'));
    });
}
</script>
<template>
  <ElDialog v-model="visible" :title="operation.title" :close-on-click-modal="false" :close-on-press-escape="!busy" :show-close="!busy" @closed="emit('close')">
    <form @submit.prevent="submit">
      <p v-if="operation.message">{{operation.message}}</p>
      <label v-if="operation.name!==undefined">
        名称
        <ElInput v-model="name" aria-label="名称" :maxlength="255" />
      </label>
      <Picker v-if="operation.spaces&&drive" :api="drive" :spaces="operation.spaces" @select="target=$event" />
      <p v-if="error" role="alert">{{error}}</p>
      <div class="dialog-actions">
        <ElButton native-type="submit" type="primary" :disabled="busy||!!operation.spaces&&!target">{{operation.label}}</ElButton>
        <ElButton :disabled="busy" @click="visible=false">取消操作</ElButton>
      </div>
    </form>
  </ElDialog>
</template>
