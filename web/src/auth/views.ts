import { createApp, h } from 'vue';
import AccountView from './AccountView.vue';
import type { IdentityStore } from './store.ts';
export function accountView(store:IdentityStore,route:'login'|'register'|'account'|'password',showError:(message:string)=>void){
 const root=document.createElement('section');root.className='account-page';
 const app=createApp({setup:()=>()=>h(AccountView,{store,route,showError})});app.mount(root);
 return {root,destroy:()=>app.unmount()};
}
