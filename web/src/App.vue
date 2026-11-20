<script setup lang="ts">
import { computed, onMounted, ref, watch } from 'vue';
import { ElButton, ElDialog, ElDivider, ElInput, ElProgress, ElSelect } from 'element-plus';
import ElOption from './components/SelectOption.ts';
import { Folder, Search, Upload, User } from '@element-plus/icons-vue';
import type { IdentityState } from './auth/store.ts';
import type { Quota } from './drive/protocol.ts';
import { validateSearch } from './drive/protocol.ts';
import { formatBytes, quotaPercent } from './components/quantity.ts';
import 'element-plus/es/components/divider/style/css';
import 'element-plus/es/components/select/style/css';
import 'element-plus/es/components/option/style/css';
const props = defineProps<{
    state: Readonly<IdentityState> | undefined;
    route: string;
    quota: Quota | null;
    nodes: {
        nav: HTMLElement;
        notice: HTMLElement;
        retry: HTMLElement;
        content: HTMLElement;
    };
}>();
const emit = defineEmits<{
    search: [
        kind: 'private' | 'public',
        query: string
    ];
    space: [
        kind: 'private' | 'public',
        trash: boolean
    ];
    logout: [
    ];
}>();
const query = ref('');
const kind = ref<'private' | 'public'>('private');
const searchError = ref('');
const logoutVisible = ref(false);
const activeSpace = ref('private');
const blocked = computed(() => props.state?.verification !== 'verified' || props.state.busy);
function space(kind: 'private' | 'public', trash: boolean) { if (blocked.value)
    return; activeSpace.value = kind + (trash ? '-trash' : ''); emit('space', kind, trash); }
const content = ref<HTMLElement>();
const feedback = ref<HTMLElement>();
const authenticated = computed(() => props.state?.phase === 'authenticated');
const accountActive = computed(() => ['account', 'password', 'capacity', 'admin'].includes(props.route));
onMounted(() => {
    content.value!.append(props.nodes.content);
    feedback.value!.append(props.nodes.notice, props.nodes.retry);
});
watch(() => props.state?.epoch, () => { query.value = ''; searchError.value = ''; });
function search() {
    if (props.state?.verification !== 'verified' || props.state.busy)
        return;
    try {
        validateSearch(query.value);
        searchError.value = '';
        emit('search', kind.value, query.value);
    }
    catch {
        searchError.value = '搜索词须为 1–128 个 UTF-8 字节，不含控制字符。';
    }
}
function searchKey(event: Event) {
    if (event instanceof KeyboardEvent && event.key === 'Enter' && !event.isComposing) {
        event.preventDefault();
        search();
    }
}
</script>

<template>
  <div class="desktop-shell" :class="[{ 'anonymous-shell': !authenticated }, `route-${route}`]">
    <header class="topbar">
      <h1 id="app-title">
        <a class="brand" href="https://github.com/Juruoer/ANOF" target="_blank" rel="noopener noreferrer">ANOF</a>
      </h1>
      <form v-if="authenticated" class="global-search" @submit.prevent="search">
        <ElInput v-model="query" aria-label="按名称搜索所选空间" placeholder="按名称搜索（回车）" :prefix-icon="Search" @keydown="searchKey">
          <template #prepend>
            <ElSelect v-model="kind" aria-label="搜索范围" style="width: 115px">
              <ElOption value="private" label="个人空间" />
              <ElOption value="public" label="公共空间" />
            </ElSelect>
          </template>
        </ElInput>
      </form>
      <p v-else class="brand-caption">文件有序，生活从容</p>
      <div v-if="authenticated" class="topbar-end">
        <div class="header-quota">
          <template v-if="quota">
            <div class="quota-heading">
              <span>{{ formatBytes(quota.used.bytes) }} / {{ formatBytes(quota.limit.bytes) }}</span>
              <a href="#/capacity">详情</a>
            </div>
            <ElProgress :percentage="quotaPercent(quota.used.bytes, quota.limit.bytes)" :show-text="false" aria-label="个人空间已用比例" />
          </template>
          <a v-else href="#/capacity">容量详情</a>
        </div>
        <nav aria-label="应用导航" class="top-links">
          <a href="#/files" :aria-current="route === 'files' ? 'page' : undefined">
            <Folder class="ui-icon" aria-hidden="true" />
            文件管理
          </a>
          <ElDivider direction="vertical" />
          <a href="#/account" :aria-current="accountActive ? 'page' : undefined">
            <User class="ui-icon" aria-hidden="true" />
            个人中心
          </a>
          <ElDivider direction="vertical" />
          <a href="#/transfers" :aria-current="['transfers', 'upload'].includes(route) ? 'page' : undefined">
            <Upload class="ui-icon" aria-hidden="true" />
            上传管理
          </a>
        </nav>
      </div>
    </header>
    <aside class="sidebar" aria-label="页面导航">
      <nav aria-label="主导航">
        <template v-if="authenticated&&route==='files'">
          <h2>文件空间</h2>
          <button :aria-current="activeSpace==='private'?'page':undefined" @click="space('private',false)">个人空间</button>
          <button :aria-current="activeSpace==='public'?'page':undefined" @click="space('public',false)">公共空间</button>
          <button :aria-current="activeSpace==='private-trash'?'page':undefined" @click="space('private',true)">个人回收站</button>
          <button :aria-current="activeSpace==='public-trash'?'page':undefined" @click="space('public',true)">公共回收站</button>
        </template>
        <template v-else-if="authenticated&&['upload','transfers'].includes(route)">
          <h2>上传管理</h2>
          <a href="#/transfers" :aria-current="route==='transfers'?'page':undefined">上传历史</a>
          <a href="#/upload" :aria-current="route==='upload'?'page':undefined">上传文件</a>
        </template>
        <template v-else-if="authenticated">
          <h2>个人中心</h2>
          <a href="#/account" :aria-current="route==='account'?'page':undefined">账户资料</a>
          <a href="#/password" :aria-current="route==='password'?'page':undefined">修改密码</a>
          <a href="#/capacity" :aria-current="route==='capacity'?'page':undefined">容量使用</a>
          <a v-if="state?.user?.role==='administrator'" href="#/admin" :aria-current="route==='admin'?'page':undefined">管理员管理</a>
        </template>
        <template v-if="authenticated">
          <ElDivider />
          <button :disabled="blocked" @click="logoutVisible=true">退出登录</button>
        </template>
      </nav>
    </aside>
    <div class="workspace">
      <p v-if="searchError" role="alert">{{ searchError }}</p>
      <div ref="feedback" class="identity-feedback" />
      <button v-if="!authenticated&&state?.notice.includes('未确认服务端撤销')" @click="logoutVisible=true">再次发起登出</button>
      <div ref="content" class="content-scroll" />
    </div>
    <ElDialog v-model="logoutVisible" title="退出登录" :close-on-click-modal="false">
      <p>退出会停止本地上传并清除本页保留的文件。服务器已接纳的任务和浏览器下载可能继续。</p>
      <ElButton @click="logoutVisible=false">取消</ElButton>
      <ElButton type="primary" @click="logoutVisible=false;emit('logout')">确认退出登录</ElButton>
    </ElDialog>
  </div>
</template>
