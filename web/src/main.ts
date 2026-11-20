import './components/components.ts';
import 'element-plus/es/components/breadcrumb/style/css';
import 'element-plus/es/components/breadcrumb-item/style/css';
import 'element-plus/es/components/tooltip/style/css';
import { notify, clearNotifications } from './components/notifications.ts';
import { setProtectedAdmission } from './components/protected.ts';
import { uploadDialog } from './transfer/dialog.ts';
import {TransferView} from './transfer/views.ts';
import {mountTransferPanel} from './transfer/panel.ts';
import {TransferSession} from './transfer/session.ts';
import {AdminView} from './admin/views.ts';
import {AdminApi} from './admin/api.ts';
import {DriveView} from './drive/views.ts';
import {DriveApi} from './drive/api.ts';
import {ApiClient} from './api/client.ts';
import {IdentityStore} from './auth/store.ts';
import {accountView} from './auth/views.ts';
import {button, element} from './components/dom.ts';
import {parseRoute} from './router.ts';
import {describeFailure} from './api/errors.ts';
import {mountShell} from './App.ts';
import {capacityView} from './components/capacity.ts';

const root = document.getElementById('app');
if (!root) throw new Error('Application root is missing');
const nav = element('nav'); nav.setAttribute('aria-label', '主导航');
const notice = element('p'); notice.setAttribute('role', 'status'); notice.setAttribute('aria-live', 'polite');
const content = element('div');
const retry = button('重新核对身份', () => { void store.refresh(); });
root.replaceChildren(notice, retry, content);
const api = location.protocol === 'https:' ? new ApiClient(location.origin) : null;
const store = api ? new IdentityStore(api) : null!;
if (!api) {
    retry.hidden = true;
    notice.textContent = '请通过配置的同源 HTTPS 入口访问 ANOF。';
} else {
    const warnBeforeUnload = (event: BeforeUnloadEvent) => { event.preventDefault(); event.returnValue = ''; };
    const transfers = new TransferSession(api, pending => {
        if (pending) window.addEventListener('beforeunload', warnBeforeUnload);
        else window.removeEventListener('beforeunload', warnBeforeUnload);
    });
    let pendingSearch: {kind:'private'|'public';query:string}|null = null;
    const shell = mountShell(root,{nav,notice,retry,content},(kind,query)=>{
        if(store.state.verification!=='verified'||store.state.busy)return;
        pendingSearch={kind,query};
        if(location.hash==='#/files')render(); else location.hash='#/files';
    },(kind,trash)=>{if(!gated&&view instanceof DriveView)void view.openSpace(kind,trash);},()=>{void store.logout().catch(error=>showError(describeFailure(error)));});
    const panelHost = element('div'); document.body.append(panelHost);
    const transferPanel = mountTransferPanel(panelHost);
    let quotaKey = '';

    let uploadModal:ReturnType<typeof uploadDialog>|null=null;

    let view: {root: HTMLElement; destroy(): void} | null = null;
    let viewKey = '';
    let epoch = store.state.epoch;
    let gated = true;
    setProtectedAdmission(()=>!gated&&store.state.phase==='authenticated');
    const showError = (message: string) => { notice.textContent = message; };
    const discard = () => {
        // 密码仅留在当前表单内存；身份失效、离开表单或提交后清空。
        for (const input of content.querySelectorAll<HTMLInputElement>('input[type=password]')) input.value = '';
        uploadModal?.close();uploadModal=null;view?.destroy(); view = null; viewKey = '';
        content.replaceChildren();
    };
    // 保留焦点和输入节点，阻止尚未核实身份下的操作；请求层还会再次检查准入。
    for (const type of ['click', 'auxclick', 'contextmenu', 'submit', 'keydown']) content.addEventListener(type, event => {
        if (!gated) return;
        const target = event.target instanceof Element ? event.target : null;
        if (type === 'submit' || (['click', 'auxclick', 'contextmenu'].includes(type) && target?.closest('button,a')) ||
            (type === 'keydown' && event instanceof KeyboardEvent && event.key === 'Enter')) {
            event.preventDefault(); event.stopImmediatePropagation();
        }
    }, true);
    let previousNotice = '';
    function render(): void {
        const state = store.state;
        if (state.epoch !== epoch) { clearNotifications(); discard(); transfers.clear(); pendingSearch=null; shell.setQuota(null); epoch = state.epoch; }
        gated = state.verification !== 'verified' || state.busy;
        if (gated) transfers.pause();
        transferPanel.bind(state.user ? transfers.get(state.user) : null, gated);
        content.setAttribute('aria-busy', String(gated));
        const transient = state.notice === '显示名称已更新。';
        if (transient && state.notice !== previousNotice) notify(state.notice, 'success');
        previousNotice = state.notice;
        notice.textContent = state.verification === 'pending' || transient ? '' : state.notice;
        retry.hidden = state.verification !== 'failed' && !state.notice.includes('未确认服务端撤销');
        retry.disabled = state.busy || store.checking;
        const authenticated = state.phase === 'authenticated';
        let route = parseRoute(location.hash);
        if (!authenticated && route && !['login','register'].includes(route)) route = 'login';
        if (authenticated && (route === 'login' || route === 'register')) route = 'files';
        shell.update(state,route ?? 'unknown');
        if(authenticated && state.user && !gated && quotaKey!==`${state.epoch}|${route}`) {
            const requestedEpoch=state.epoch, requestedKey=`${state.epoch}|${route}`; quotaKey=requestedKey;
            void new DriveApi(api!,state.user).spaces().then(spaces=>{
                if(store.state.epoch===requestedEpoch && quotaKey===requestedKey && store.state.verification==='verified') shell.setQuota(spaces.find(s=>s.kind==='private')!.quota);
            }).catch(()=>{if(store.state.epoch===requestedEpoch)quotaKey='';});
        }
        if (state.phase === 'checking' || state.phase === 'error') return;
        const key = `${state.epoch}|${route}`;
        // 核对中不创建可能发请求的新视图；当前 DOM 和焦点仍保留。
        if (key !== viewKey && !gated) {
            discard(); viewKey = key;
            if (route === 'files' && state.user) view = new DriveView(new DriveApi(api!,state.user),target=>{if(gated||!store.state.user)return;uploadModal=uploadDialog(content,new DriveApi(api!,store.state.user),transfers.get(store.state.user),target);});
            else if (route === 'admin' && state.user?.role === 'administrator') view = new AdminView(new AdminApi(api!,state.user));
            else if (route === 'capacity' && state.user) view = capacityView(new DriveApi(api!,state.user),quota=>shell.setQuota(quota));
            else if ((route === 'transfers'||route==='upload') && state.user) { view = new TransferView(api!,state.user,transfers.get(state.user),route==='upload'); }
            else {
                if(route===null || route==='admin') {
                    const page=element('p',route===null?'页面不存在。':'此入口仅供管理员使用。');view={root:page,destroy:()=>{}};
                } else view=accountView(store,route as 'login'|'register'|'account'|'password',showError);
            }
            content.replaceChildren(view.root);
        }
        if(!gated && view instanceof DriveView && pendingSearch) {
            const search=pendingSearch;pendingSearch=null;void view.search(search.kind,search.query);
        }
        if (state.user && state.verification === 'verified') {
            const facts: Record<string,string> = {'登录名':state.user.login,'显示名称':state.user.display_name,'角色':state.user.role === 'administrator' ? '管理员' : '成员'};
            for (const node of content.querySelectorAll<HTMLElement>('[data-account-field]')) node.textContent = facts[node.dataset.accountField!] ?? '';
        }
    }
    store.subscribe(render);
    window.addEventListener('hashchange', () => { render(); });
    window.addEventListener('pagehide', () => { store.suspend(); });
    window.addEventListener('pageshow', event => { if (event.persisted) void store.refreshAutomatically(); });
    document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'visible') void store.refreshAutomatically(); });
    render(); void store.refreshAutomatically();
}
