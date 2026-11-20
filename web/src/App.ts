import { createApp, h, ref, shallowRef } from 'vue';
import App from './App.vue';
import type { IdentityState } from './auth/store.ts';
import type { Quota } from './drive/protocol.ts';

// 此适配器仅负责挂载；布局位于 App.vue，业务服务由 main 持有。
export function mountShell(root: HTMLElement, nodes: {nav:HTMLElement;notice:HTMLElement;retry:HTMLElement;content:HTMLElement}, search: (kind:'private'|'public',query:string)=>void, openSpace:(kind:'private'|'public',trash:boolean)=>void, logout:()=>void) {
  const state = shallowRef<Readonly<IdentityState>>();
  const quota = shallowRef<Quota|null>(null);
  const route = ref('account');
  const app = createApp({setup: () => () => h(App, {state:state.value,quota:quota.value,route:route.value,nodes,onSearch:search,onSpace:openSpace,onLogout:logout})});
  app.mount(root);
  return {
    update(next:Readonly<IdentityState>,currentRoute:string){state.value=next;route.value=currentRoute;},
    setQuota(value:Quota|null){quota.value=value;},
    destroy(){app.unmount();},
  };
}
