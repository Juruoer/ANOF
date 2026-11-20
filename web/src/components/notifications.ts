import { createUploadNotices } from '../composables/upload-notices.ts';
import { ElNotification } from 'element-plus';
import 'element-plus/es/components/notification/style/css';

export type NoticeKind = 'success' | 'error' | 'warning' | 'info';
const active: ReturnType<typeof ElNotification>[] = [];
export function notify(message: string, type: NoticeKind = 'info'): void {
  if (active.length >= 3) active.shift()!.close();
  const notification = ElNotification({ message, type, duration: 4500, showClose: true, position: 'top-right', onClose: () => {
    const index = active.indexOf(notification); if (index >= 0) active.splice(index, 1);
  }});
  active.push(notification);
}
export function clearNotifications(): void { for (const notification of active.splice(0)) notification.close(); }

export const uploadNotifications = () => createUploadNotices(notify);
