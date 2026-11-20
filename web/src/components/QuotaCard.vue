<script setup lang="ts">
import { ElProgress } from './components.ts';
import { formatBytes, quotaPercent } from './quantity.ts';
import type { Quota } from '../drive/protocol.ts';
defineProps<{
    title: string;
    quota: Quota;
}>();
const quantities = [['limit', '上限'], ['used', '已用'], ['reserved', '上传预留']] as const;
</script>
<template>
  <article class="quota-card">
    <h3>{{ title }}</h3>
    <ElProgress :percentage="quotaPercent(quota.used.bytes,quota.limit.bytes)" />
    <dl>
      <template v-for="[key,label] in quantities" :key="key">
        <dt>{{ label }}</dt>
        <dd>{{ formatBytes(quota[key].bytes) }} · {{ quota[key].nodes }} 个节点</dd>
      </template>
    </dl>
    <p v-if="quota.limit.bytes==='0'">字节额度为零；是否可创建节点仍由服务器核对。</p>
  </article>
</template>
