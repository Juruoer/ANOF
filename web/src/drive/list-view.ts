import { dataTable, dateText } from '../components/table.ts';
import { formatBytes } from '../components/quantity.ts';
import type { Sort } from '../api/pagination.ts';
import type { Node } from './protocol.ts';
export function fileList(rows:{node:Node;actions:HTMLElement[]}[], operations:{remove:(nodes:Node[])=>void;move:(nodes:Node[])=>void;download:(nodes:Node[])=>void;sort:(sort:Sort)=>void},sort:Sort) {
  return dataTable({label:'文件列表',rows:rows.map(r=>r.node),sort,onSort:operations.sort,
    columns:[
      {key:'name',label:'名称',sortable:true,value:n=>n.name},
      {key:'kind',label:'类型',sortable:true,width:90,value:n=>n.kind==='file'?'文件':'目录'},
      {key:'size',label:'大小',sortable:true,width:110,value:n=>n.size===undefined?'—':formatBytes(n.size)},
      {key:'created_at',label:'创建时间',sortable:true,width:175,value:n=>dateText(n.created_at)},
      {key:'updated_at',label:'修改时间',sortable:true,width:175,value:n=>dateText(n.updated_at)},
    ],actions:n=>rows.find(r=>r.node.id===n.id)!.actions,
    bulk:[{label:'移动所选项',run:operations.move},{label:'下载所选文件',run:nodes=>operations.download(nodes.filter(n=>n.kind==='file'))},{label:'将所选项移入回收站',run:operations.remove}],
  });
}
