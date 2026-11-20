<script setup lang="ts">
import { ElInput } from '../components/components.ts';
const props = defineProps<{
    label: string;
    name: string;
    modelValue: string;
    secret?: boolean;
    hint?: string;
    autocomplete?: string;
    limit?: number;
}>();
const emit = defineEmits<{
    'update:modelValue': [
        value: string
    ];
}>();
const bytes = (value: string) => new TextEncoder().encode(value).length;
function update(value: string) { if (props.limit === undefined || bytes(value) <= props.limit)
    emit('update:modelValue', value); }
</script>
<template>
  <div class="form-field">
    <label :for="`account-${name}`">{{ label }}</label>
    <ElInput :id="`account-${name}`" :name="name" :type="secret?'password':'text'" :autocomplete="autocomplete??'off'" :model-value="modelValue" :aria-describedby="hint?`hint-${name}`:undefined" @update:model-value="update">
      <template v-if="limit" #suffix>
        <span class="input-count">{{ bytes(modelValue) }}/{{ limit }}</span>
      </template>
    </ElInput>
    <p v-if="hint" :id="`hint-${name}`" class="field-hint">{{ hint }}</p>
  </div>
</template>
