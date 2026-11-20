import { createApp, h } from 'vue';
import Dialog from './Dialog.vue';
// 挂载点保持在身份门控树内；关闭释放输入并恢复焦点。
export function dialog(host:HTMLElement,title:string,content:HTMLElement,onClose:()=>void=()=>{}) {
  const mount=document.createElement('div');host.append(mount);
  const previous=document.activeElement instanceof HTMLElement?document.activeElement:null;
  let closed=false;
  const app=createApp({setup:()=>()=>h(Dialog,{title,content,onClosed:close})});
  function close(){if(closed)return;closed=true;onClose();app.unmount();mount.remove();if(previous?.isConnected)previous.focus();}
  app.mount(mount);return{close};
}
