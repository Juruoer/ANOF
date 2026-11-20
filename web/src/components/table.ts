import {createApp,h} from 'vue';
import DataTable from './DataTable.vue';
import type { Sort } from '../api/pagination.ts';
export interface RowAction {label:string;run?:()=>void;href?:string;disabled?:boolean;reason?:string}
export interface Column<T> { key: string; label: string; value: (row:T)=>string; sortable?: boolean; width?: number }
export interface TableOptions<T extends {id:string}> {
  label:string; rows:T[]; columns:Column<T>[]; sort?:Sort; onSort?:(sort:Sort)=>void;
  actions:(row:T)=> (HTMLElement|RowAction)[]; bulk?:{label:string; run:(rows:T[])=>void}[];
}

export function dataTable<T extends {id:string}>(options:TableOptions<T>){
 const root=document.createElement('div');root.className='data-table';
 const app=createApp({setup:()=>()=>h(DataTable<T>,{options})});app.mount(root);
 return {root,destroy:()=>app.unmount()};
}
export const dateText=(value:string|null|undefined)=>value?new Date(value).toLocaleString('zh-CN',{hour12:false}):'—';
