<script setup lang="ts">
import { watch, ref } from 'vue';
import { ElDialog } from 'element-plus';
import 'element-plus/es/components/dialog/style/css';
import 'element-plus/es/components/overlay/style/css';
const props = defineProps<{
    title: string;
    content: HTMLElement;
}>();
const emit = defineEmits<{
    closed: [
    ];
}>();
const visible = ref(true);
const body = ref<HTMLElement>();
watch(body, node => { if (node)
    node.append(props.content); }, { flush: 'post' });
</script>
<template>
  <ElDialog v-model="visible" :title="title" width="680px" :append-to-body="false" :close-on-click-modal="true" @closed="emit('closed')">
    <div ref="body" />
  </ElDialog>
</template>
