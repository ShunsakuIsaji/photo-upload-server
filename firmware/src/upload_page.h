#pragma once

// アップロード画面（1ページ）。外部のCSS/JSは読み込まない。
// 写真は1枚ずつ順番に送り、写真ごとのID（X-Upload-Id）で再送時の重複を防ぐ。
static const char UPLOAD_PAGE[] = R"rawliteral(<!doctype html>
<html lang="ja"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>請求書アップロード</title>
<style>
body{font-family:-apple-system,system-ui,sans-serif;margin:0;padding:20px;background:#f5f5f7;color:#111}
h1{font-size:20px;margin:4px 0 4px}
.btn{display:block;box-sizing:border-box;width:100%;padding:18px;font-size:18px;border:0;border-radius:12px;margin:12px 0;text-align:center}
.pick{background:#fff;border:2px dashed #888;color:#111}
.send{background:#0a84ff;color:#fff}
.send:disabled{background:#aaa}
#thumbs{display:flex;flex-wrap:wrap;gap:6px}
#thumbs img{width:72px;height:72px;object-fit:cover;border-radius:6px;border:3px solid transparent;box-sizing:border-box}
#thumbs img.big{border-color:#d70015}
progress{width:100%;height:18px}
.note{font-size:13px;color:#555}
.warn{font-size:14px;color:#d70015;font-weight:600;white-space:pre-line}
#modal{position:fixed;inset:0;background:rgba(0,0,0,.5);display:none;align-items:center;justify-content:center}
#modal .box{background:#fff;border-radius:14px;padding:20px;width:82%;max-width:360px}
#mmsg{white-space:pre-line;font-size:16px;line-height:1.5}
</style></head><body>
<h1>請求書アップロード</h1>
<p id="quota" class="note"></p>
<label class="btn pick" id="pick">写真を撮影・選択<input id="file" type="file" accept="image/*" multiple hidden></label>
<p id="count" class="note">写真が選択されていません</p>
<div id="thumbs"></div>
<p id="tip" class="note" hidden>写真をタップすると選択から外せます</p>
<p id="warn" class="warn"></p>
<button id="send" class="btn send" disabled>送信</button>
<div id="prog" hidden>
<progress id="bar" max="100" value="0"></progress>
<p class="note" id="ptext"></p>
<p class="note">送信中は画面を閉じないでください</p>
</div>
<div id="modal"><div class="box"><p id="mmsg"></p><button class="btn send" id="mok">OK</button></div></div>
<script>
const $=id=>document.getElementById(id);
history.replaceState(null,'','/');
const MiB=1048576;
const BUSY_WAIT_MS=180000;  // ほかの人が送信中なら最大3分待つ
let queue=[],urls=[],sending=false;
let remain=null,limit=200*MiB,maxFile=15*MiB;  // remain は /quota から読む。読めなければM5側の判定に任せる
const mbDown=n=>(Math.floor(n/MiB*10)/10)+'MB';
const mbUp=n=>(Math.ceil(n/MiB*10)/10)+'MB';
const quotaMsg=()=>'送れる量の上限（合計'+mbDown(limit)+'）に達しました。\n1時間後か、M5StackのQRコードを読み直すと、また送れます。';
const MSG={
 auth:'有効期限が切れました。M5StackのQRコードを読み直してください。',
 type:'画像ではないファイルが含まれています。',
 size:'1枚の上限（15MB）を超える写真があります。',
 sd:'端末の保存領域が足りません。管理者に連絡してください。',
 busy:'ほかの人が送信中で、順番が回ってきませんでした。少し待ってから再送してください。',
 net:'通信に失敗しました。社内WiFiにつながっているか確認してください。',
 bad:'送信に失敗しました。'
};
function rid(){const a=new Uint8Array(16);crypto.getRandomValues(a);return Array.from(a,b=>b.toString(16).padStart(2,'0')).join('');}
function show(m){$('mmsg').textContent=m;$('modal').style.display='flex';}
$('mok').onclick=()=>{$('modal').style.display='none';};
$('file').onchange=e=>{for(const f of e.target.files){queue.push({file:f,id:rid()});}e.target.value='';render();};
async function loadQuota(){
 try{
  const x=await fetch('/quota',{cache:'no-store'});const j=await x.json();
  if(j.ok){remain=j.remain;limit=j.limit;maxFile=j.maxFile;}
  else if(j.error==='auth'){show(MSG.auth);}
 }catch(_){}
 render();
}
function render(){
 for(const u of urls)URL.revokeObjectURL(u);
 urls=[];
 const total=queue.reduce((s,q)=>s+q.file.size,0);
 $('count').textContent=queue.length?queue.length+'枚（合計'+mbUp(total)+'）を選択中':'写真が選択されていません';
 $('tip').hidden=!queue.length||sending;
 $('thumbs').innerHTML='';
 queue.forEach((q,i)=>{
  const im=document.createElement('img');const u=URL.createObjectURL(q.file);urls.push(u);im.src=u;
  if(q.file.size>maxFile)im.className='big';
  im.onclick=()=>{if(sending)return;queue.splice(i,1);render();};
  $('thumbs').appendChild(im);
 });
 if(remain!==null)$('quota').textContent='あと '+mbDown(remain)+' 送れます（1枚'+mbDown(maxFile)+'まで）';
 // 送る前に判定する。途中で上限に当たって止まることがないように
 let warn='';
 const big=queue.filter(q=>q.file.size>maxFile).length;
 if(remain!==null&&remain<=0){warn=quotaMsg();}
 else if(big){warn='1枚の上限（'+mbDown(maxFile)+'）を超える写真が'+big+'枚あります。\n赤枠の写真をタップして外してください。';}
 else if(remain!==null&&total>remain){warn='選んだ写真は合計'+mbUp(total)+'で、送れる残り（'+mbDown(remain)+'）を超えています。\n写真をタップして枚数を減らしてください。';}
 $('warn').textContent=warn;
 $('pick').hidden=sending;
 $('send').disabled=sending||!queue.length||!!warn;
}
function post(q,onp){return new Promise(res=>{
 const x=new XMLHttpRequest();
 x.open('POST','/upload');
 x.setRequestHeader('X-Upload-Id',q.id);
 x.timeout=120000;
 x.upload.onprogress=e=>{if(e.lengthComputable)onp(e.loaded);};
 x.onload=()=>{let j={};try{j=JSON.parse(x.responseText);}catch(_){}
  res({ok:x.status===200&&j.ok===true,error:j.error||(x.status===200?null:'bad'),remain:j.remain});};
 x.onerror=()=>res({ok:false,error:'net'});
 x.ontimeout=()=>res({ok:false,error:'net'});
 const fd=new FormData();fd.append('file',q.file,'photo');x.send(fd);
});}
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
$('send').onclick=async()=>{
 const items=queue.slice();
 const total=items.reduce((s,q)=>s+q.file.size,0)||1;
 let done=0,ok=0,lastErr=null;const failed=[];
 sending=true;render();$('prog').hidden=false;$('bar').value=0;
 for(let i=0;i<items.length;i++){
  const q=items[i];let r,netTries=0,waited=0;
  $('ptext').textContent=ok+' / '+items.length+'枚';
  while(true){
   r=await post(q,l=>{$('bar').value=(done+l)/total*100;});
   if(r.error==='busy'&&waited<BUSY_WAIT_MS){
    $('ptext').textContent=ok+' / '+items.length+'枚　ほかの人が送信中のため順番待ち…';
    await sleep(2000);waited+=2000;continue;
   }
   if(r.error==='net'&&++netTries<5){await sleep(2000);continue;}
   break;
  }
  if(typeof r.remain==='number')remain=r.remain;
  if(r.ok){ok++;}else{failed.push(q);lastErr=r.error;
   if(r.error==='auth'||r.error==='quota'){failed.push(...items.slice(i+1));break;}}
  done+=q.file.size;$('bar').value=done/total*100;
  $('ptext').textContent=ok+' / '+items.length+'枚';
 }
 sending=false;queue=failed;render();$('prog').hidden=true;
 const errMsg=lastErr==='quota'?quotaMsg():(MSG[lastErr]||MSG.bad);
 const retry=lastErr!=='auth'&&lastErr!=='quota';
 if(!failed.length){show(ok+'枚送信しました。');}
 else{show(ok+'枚送信しました。\n'+failed.length+'枚は送れませんでした。\n'+errMsg+(retry?'\n「送信」を押すと残りを再送します。':''));}
};
loadQuota();
</script></body></html>)rawliteral";

static const char DENIED_PAGE[] = R"rawliteral(<!doctype html>
<html lang="ja"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>請求書アップロード</title></head>
<body style="font-family:-apple-system,system-ui,sans-serif;padding:24px">
<h1 style="font-size:20px">QRコードの有効期限が切れています</h1>
<p>M5Stackの画面に表示されているQRコードを、もう一度カメラで読み取ってください。</p>
</body></html>)rawliteral";
