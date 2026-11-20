<script setup lang="ts">
import { ref, shallowRef, onMounted, onBeforeUnmount } from 'vue';
import { ElInput, ElButton } from 'element-plus';
import Picker from '../drive/Picker.vue';
import type { DriveApi } from '../drive/api.ts';
import type { Node, Space } from '../drive/protocol.ts';
import { validateName } from '../drive/protocol.ts';
import type { TransferStore } from './store.ts';
import type { Upload } from './protocol.ts';
import { describeFailure } from '../api/errors.ts';
import { protectedAction } from '../components/protected.ts';
const props = defineProps<{
    drive: DriveApi;
    store: TransferStore;
    fixed?: Node;
    repeat?: Upload;
}>();
const emit = defineEmits<{
    done: [
    ];
    cancel: [
    ];
}>();
const files = shallowRef<File[]>([]), names = ref<string[]>([]), status = ref(''), target = shallowRef<Node | null>(props.fixed ?? null), spaces = shallowRef<Space[]>([]);
const controller = new AbortController();
let alive = true;
onMounted(() => { if (!props.fixed)
    void props.drive.spaces(controller.signal).then(value => { if (alive)
        spaces.value = value; }).catch(e => { if (alive)
        status.value = describeFailure(e); }); });
onBeforeUnmount(() => { alive = false; controller.abort(); files.value = []; names.value = []; });
function select(selected: File[]) { if (selected.length > 16 || props.repeat && selected.length !== 1) {
    status.value = props.repeat ? '重新上传请选择一个文件。' : '最多选择 16 个文件。';
    return;
} files.value = selected; names.value = selected.map(f => props.repeat?.name ?? f.name); status.value = ''; }
function choose(event: Event) { select(Array.from((event.target as HTMLInputElement).files ?? [])); }
function drop(event: DragEvent) { select(Array.from(event.dataTransfer?.files ?? [])); }
function submit() { protectedAction(() => { try {
    if (!target.value)
        throw Error('请选择目标目录。');
    const selected = files.value.map((file, i) => new File([file], validateName(names.value[i]!), { type: file.type, lastModified: file.lastModified }));
    props.store.enqueue(selected, target.value);
    files.value = [];
    names.value = [];
    emit('done');
    void props.store.start();
}
catch (e) {
    status.value = e instanceof Error ? e.message : describeFailure(e);
} }); }
</script>
<template>
  <form @submit.prevent="submit">
    <label>
      选择上传文件（最多 16 个）
      <input type="file" :multiple="!repeat" @change="choose" />
    </label>
    <div class="upload-drop" @dragover.prevent @drop.prevent="drop">拖放文件到此处，或使用文件选择按钮</div>
    <ul class="upload-file-list" aria-label="本次选择的文件">
      <li v-for="(file,index) in files" :key="index">
        <ElInput v-model="names[index]" :aria-label="`上传名称：${file.name}`" :title="names[index]" />
      </li>
    </ul>
    <p v-if="fixed">上传位置：{{fixed.name||'空间根目录'}}</p>
    <Picker v-else-if="spaces.length" :api="drive" :spaces="spaces" @select="target=$event" />
    <p v-if="status" role="alert">{{status}}</p>
    <div class="dialog-actions">
      <ElButton native-type="submit" type="primary" :disabled="!target||!files.length">确认上传</ElButton>
      <ElButton @click="emit('cancel')">取消</ElButton>
    </div>
  </form>
</template>
