<script setup lang="ts">
import { ref } from 'vue';
import { ElDialog, ElButton, ElInput } from 'element-plus';
import type { Quota } from '../drive/protocol.ts';
import { formatBytes } from '../components/quantity.ts';
import { inputQuantity } from './protocol.ts';
import { describeFailure } from '../api/errors.ts';
import { protectedAction } from '../components/protected.ts';
const props = defineProps<{
    title: string;
    fields: [
        string,
        string
    ][];
    quota?: Quota;
    save: (values: string[]) => Promise<void>;
}>();
const emit = defineEmits<{
    close: [
    ];
}>();
const visible = ref(true), values = ref(props.fields.map(f => f[1])), busy = ref(false), error = ref('');
function submit() { if (busy.value)
    return; let checked: string[]; try {
    checked = values.value.map(inputQuantity);
}
catch (e) {
    error.value = describeFailure(e);
    return;
} protectedAction(() => { busy.value = true; void props.save(checked).then(() => { visible.value = false; }).catch(e => { error.value = describeFailure(e); }).finally(() => { busy.value = false; }); }); }
</script>
<template>
  <ElDialog v-model="visible" :title="title" :close-on-click-modal="false" @closed="emit('close')">
    <dl v-if="quota">
      <template v-for="[label,value] in [['上限',quota.limit],['已用',quota.used],['预留',quota.reserved]] as const" :key="label">
        <dt>{{label}}</dt>
        <dd>{{formatBytes(value.bytes)}} / {{value.nodes}} 个节点</dd>
      </template>
    </dl>
    <form @submit.prevent="submit">
      <label v-for="(field,index) in fields" :key="field[0]">
        {{field[0]}}
        <ElInput v-model="values[index]" :aria-label="field[0]" inputmode="numeric" :maxlength="19" />
      </label>
      <p v-if="error" role="alert">{{error}}</p>
      <ElButton native-type="submit" :disabled="busy">{{fields.length===2?'保存配额':'保存内容预算'}}</ElButton>
      <ElButton :disabled="busy" @click="visible=false">取消操作</ElButton>
    </form>
  </ElDialog>
</template>
