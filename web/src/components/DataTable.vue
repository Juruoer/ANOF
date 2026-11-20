<script setup lang="ts" generic="T extends {id:string}">
import { computed, shallowRef, watch } from 'vue';
import { ElTable, ElTableColumn, ElButton } from 'element-plus';
import { protectedAction } from './protected.ts';
import RowActions from './RowActions.vue';
import type { TableOptions } from './table.ts';
import 'element-plus/es/components/table/style/css';
import 'element-plus/es/components/table-column/style/css';
const { options } = defineProps<{
    options: TableOptions<T>;
}>();
const selected = shallowRef<T[]>([]);
watch(() => options.rows, () => { selected.value = []; });
function bulk(action: {
    run: (rows: T[]) => void;
}) { protectedAction(() => action.run([...selected.value])); }
const defaultSort = computed(() => options.sort ? { prop: options.sort.by, order: options.sort.order === 'asc' ? 'ascending' as const : 'descending' as const } : { prop: '', order: 'ascending' as const });
function select(rows: T[]) { selected.value = rows.map(row => options.rows.find(item => item.id === row.id)!); }
function sort({ prop, order }: {
    prop: string | null;
    order: string | null;
}) { if (order && prop)
    options.onSort?.({ by: prop, order: order === 'ascending' ? 'asc' : 'desc' }); }
</script>
<template>
  <div class="data-table">
    <div v-if="options.bulk?.length" class="selection-toolbar">
      <span>已选 {{ selected.length }} 项（仅当前页）</span>
      <ElButton v-for="action in options.bulk" :key="action.label" :disabled="!selected.length" @click="bulk(action)">{{ action.label }}</ElButton>
    </div>
    <ElTable :data="options.rows" row-key="id" :aria-label="options.label" empty-text="暂无内容" :default-sort="defaultSort" @selection-change="select" @sort-change="sort">
      <ElTableColumn v-if="options.bulk?.length" type="selection" :width="48" />
      <ElTableColumn v-for="column in options.columns" :key="column.key" :prop="column.key" :label="column.label" :sortable="column.sortable?'custom':false" :sort-orders="['ascending','descending']" v-bind="column.width?{width:column.width}:{}" show-overflow-tooltip>
        <template #default="{row}">{{ column.value(row) }}</template>
      </ElTableColumn>
      <ElTableColumn label="操作" :width="180">
        <template #default="{row}">
          <RowActions :actions="options.actions(row)" />
        </template>
      </ElTableColumn>
    </ElTable>
  </div>
</template>
