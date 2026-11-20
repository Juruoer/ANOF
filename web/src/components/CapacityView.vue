<script setup lang="ts">
import { onBeforeUnmount, ref, shallowRef } from 'vue';
import { ElButton } from './components.ts';
import QuotaCard from './QuotaCard.vue';
import type { DriveApi } from '../drive/api.ts';
import type { Space, Quota } from '../drive/protocol.ts';
import { describeFailure } from '../api/errors.ts';
const { api } = defineProps<{
    api: DriveApi;
}>();
const emit = defineEmits<{
    quota: [
        value: Quota
    ];
}>();
const spaces = shallowRef<Space[]>([]), notice = ref(''), loading = ref(false);
const controller = new AbortController();
let alive = true;
async function read() {
    if (loading.value)
        return;
    loading.value = true;
    notice.value = '';
    try {
        const result = await api.spaces(controller.signal);
        if (alive) {
            spaces.value = result;
            emit('quota', result.find(space => space.kind === 'private')!.quota);
        }
    }
    catch (error) {
        if (alive)
            notice.value = describeFailure(error);
    }
    finally {
        loading.value = false;
    }
}
onBeforeUnmount(() => { alive = false; controller.abort(); });
void read();
</script>
<template>
  <div>
    <h2>容量使用</h2>
    <p>已用包含回收站；预留属于尚未完成的上传。公共贡献额度与个人空间分开计算。</p>
    <p role="status">{{ notice }}</p>
    <ElButton :disabled="loading" @click="read">刷新容量</ElButton>
    <div class="quota-grid">
      <template v-for="space in spaces" :key="space.id">
        <QuotaCard :title="space.kind==='private'?'个人空间':'公共空间'" :quota="space.quota" />
        <QuotaCard v-if="space.my_contribution_quota" title="我的公共贡献" :quota="space.my_contribution_quota" />
      </template>
    </div>
  </div>
</template>
