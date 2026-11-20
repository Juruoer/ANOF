import { createApp,h } from 'vue';
import CapacityView from './CapacityView.vue';
import type { DriveApi } from '../drive/api.ts';
import type { Quota } from '../drive/protocol.ts';
export function capacityView(api:DriveApi,onQuota:(value:Quota)=>void){
 const root=document.createElement('section');root.className='capacity-page';
 const app=createApp({setup:()=>()=>h(CapacityView,{api,onQuota})});app.mount(root);
 return {root,destroy:()=>app.unmount()};
}
