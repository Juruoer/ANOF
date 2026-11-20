<script setup lang="ts">
import { ref, onMounted, onBeforeUnmount } from 'vue';
import { DestinationPicker } from './picker.ts';
import type { DriveApi } from './api.ts';
import type { Space, Node } from './protocol.ts';
const props = defineProps<{
    api: DriveApi;
    spaces: Space[];
}>();
const emit = defineEmits<{
    select: [
        node: Node | null
    ];
}>();
const host = ref<HTMLElement>();
let picker: DestinationPicker | undefined;
onMounted(() => { picker = new DestinationPicker(props.api, props.spaces, node => emit('select', node)); host.value!.append(picker.root); });
onBeforeUnmount(() => picker?.destroy());
</script>
<template>
  <div ref="host" />
</template>
