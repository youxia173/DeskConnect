// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
// Self contained: the viewer also works over a direct cable with no internet access.
inline constexpr char webViewerPage[] = R"HTML(<!doctype html>
<!--
 * QR Code generator library (C++)
 *
 * Copyright (c) Project Nayuki. (MIT License)
 * https://www.nayuki.io/page/qr-code-generator-library
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 * - The above copyright notice and this permission notice shall be included in
 *   all copies or substantial portions of the Software.
 * - The Software is provided "as is", without warranty of any kind, express or
 *   implied, including but not limited to the warranties of merchantability,
 *   fitness for a particular purpose and noninfringement. In no event shall the
 *   authors or copyright holders be liable for any claim, damages or other
 *   liability, whether in an action of contract, tort or otherwise, arising from,
 *   out of or in connection with the Software or the use or other dealings in the
 *   Software.
 -->
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<title>DeskConnect · 屏幕共享</title><link rel="icon" href="data:,">
<style>
*{box-sizing:border-box}body{margin:0;background:#0d0e12;color:#edf0f7;font:15px system-ui,sans-serif}
main{display:flex;flex-direction:column;height:100vh;height:100dvh;background:#0d0e12}
header,footer{display:flex;align-items:center;gap:12px;padding:12px 4vw;background:#17191f}
header{border-bottom:1px solid #30333d}b{font-size:18px;letter-spacing:.3px}
#latency{font:13px system-ui;font-variant-numeric:tabular-nums;color:#90e4bc;white-space:nowrap}
header{flex-wrap:wrap;gap:6px 12px}#state{margin-left:auto;font-size:13px;color:#90d2ff}section{display:grid;place-items:center;flex:1;min-height:0;overflow:auto}
form{width:min(90%,370px);background:#191b22;padding:26px;border:1px solid #30333d;border-radius:16px}
h1{margin:0 0 8px;font-size:22px}p{color:#b0b8c9;margin:6px 0 18px;line-height:1.6}
input,button{font:inherit;border:1px solid #454955;border-radius:8px;background:#262932;color:inherit;padding:10px 15px}
input{width:100%;background:#101116;font-size:18px;letter-spacing:3px}button{cursor:pointer}
form button{display:block;width:100%;background:#81caff;color:#0b1821;font-weight:600;margin-top:16px}
button:disabled{opacity:.55}footer{justify-content:center;flex-wrap:wrap;gap:8px;padding:8px}
#viewport{overflow:auto;background:#050507;min-height:0;min-width:0;flex:1}
canvas,video{display:block;width:100%;height:100%;object-fit:contain;margin:auto}
[hidden]{display:none!important}#msg{color:#ffbeae;min-height:18px;font-size:13px;margin-top:10px}
@media(max-width:500px){header{font-size:13px}button{padding:8px 12px}b{font-size:16px}}
</style></head>
<body><main id="page"><header><b>DeskConnect</b><span>屏幕共享</span><span id="state">仅观看</span><span id="latency" hidden title="从共享方开始采集到浏览器绘制画面的估算时间">延时测量中</span></header>
<section id="entry"><form id="join"><h1>加入屏幕共享</h1><p>请输入共享方提供的本次访问码</p>
<input id="code" type="password" placeholder="访问码" aria-label="访问码" required maxlength="64" autocomplete="off">
<button id="go">开始观看</button><div role="alert" id="msg"></div></form></section>
<div id="viewport" hidden><canvas id="video"></canvas><video id="live" autoplay muted playsinline hidden></video></div>
<footer id="bar" hidden><button id="sound" disabled>等待声音状态</button><button id="zoom">原始像素</button><button id="full">全屏</button><button id="leave">退出观看</button></footer>
</main>
<script>
'use strict';
const $=id=>document.getElementById(id), canvas=$('video'), ctx=canvas.getContext('2d');
let controller=null, audio=null, nextTime=0, latest=null, drawing=false;
let nativeSize=false;
const live=$('live');
function connectAudio(token){
 if(!audio||!token||!token.showRTC||token.audioSource||!token.soundTrack)return;
 try{
  token.audioSource=audio.createMediaStreamSource(new MediaStream([token.soundTrack]));
  token.audioSource.connect(audio.destination);
 }catch(e){fallback(token)}
}
function stopRTC(token){
 clearInterval(token.monitor);
 if(token.frameHandle!=null&&live.cancelVideoFrameCallback)live.cancelVideoFrameCallback(token.frameHandle);
 if(token.audioSource){token.audioSource.disconnect();token.audioSource=null}
 if(token.pc){token.pc.ontrack=token.pc.onconnectionstatechange=null;token.pc.close();token.pc=null}
 token.soundTrack=null;token.showRTC=false;
 live.onloadeddata=live.onresize=null;live.pause();live.srcObject=null;live.hidden=true;
 canvas.hidden=false;resizeVideo();
}
async function signal(token,body){
 const resp=await fetch('/rtc',{method:'POST',headers:{'X-DeskConnect':'rtc'},
  body:token.rtcId+body,signal:token.signal,cache:'no-store'});
 if(!resp.ok)throw Error('RTC signaling failed');
}
function fallback(token,notify=true){
 if(controller!==token||!token.rtcId)return;
 if(notify)signal(token,'F').catch(()=>{});
 setTimeout(()=>{
  if(controller===token&&!token.drawn)end('切换兼容模式失败，请重新加入');
 },8000);
 token.rtcId=null;stopRTC(token);
 token.fpsStart=token.fps=token.drawn=0;
 $('state').textContent='切换兼容模式…';
}
async function negotiate(token,offer){
 if(controller!==token||token.rtcId)return;
 token.rtcId=offer.slice(0,32);
 $('state').textContent='正在建立 WebRTC 连接…';
 try{
  const pc=token.pc=new RTCPeerConnection({iceServers:[],bundlePolicy:'max-bundle'});
  const stream=new MediaStream();
  const valid=()=>controller===token&&token.pc===pc;
  pc.onconnectionstatechange=()=>{
   if(valid()&&['disconnected','failed'].includes(pc.connectionState))fallback(token);
  };
  pc.ontrack=({track,receiver})=>{
   if(!valid())return;
   try{if('jitterBufferTarget' in receiver)receiver.jitterBufferTarget=0;
       else if('playoutDelayHint' in receiver)receiver.playoutDelayHint=0}catch(e){}
   // Chromium starts decoding the remote audio track only after it belongs
   // to a playing media element. Web Audio controls audible output separately.
   stream.addTrack(track);
   if(track.kind==='audio'){token.soundTrack=track;connectAudio(token)}
   if(track.kind==='video'){live.srcObject=stream;live.play().catch(()=>{})}
  };
  let last=performance.now(),lastMedia=0;
  const ready=()=>{
   if(!valid()||!live.videoWidth||token.showRTC)return;
   token.showRTC=true;latest=null;last=performance.now();token.drawn=last;
   token.fpsStart=last;token.frames=token.fps=0;token.capture=undefined;
   live.hidden=false;canvas.hidden=true;resizeVideo();connectAudio(token);
   $('state').textContent='WebRTC · '+live.videoWidth+' × '+live.videoHeight;
  };
  live.onloadeddata=ready;live.onresize=()=>{if(valid())resizeVideo()};
  const onFrame=(now,meta)=>{
   if(!valid())return;
   ready();last=performance.now();token.drawn=meta.expectedDisplayTime||now;
   if(Number.isFinite(meta.rtpTimestamp)&&Number.isFinite(token.offset)){
    // RTP uses 90 ticks per millisecond. Resolve its 32-bit wrap near the synchronized clock.
    const hostNow=token.drawn-token.offset;
    token.capture=hostNow+((meta.rtpTimestamp-Math.round(hostNow*90))|0)/90;
   }
   token.frames++;
   if(token.drawn-token.fpsStart>=1000){
    token.fps=Math.round(token.frames*1000/(token.drawn-token.fpsStart));
    token.frames=0;token.fpsStart=token.drawn;
    $('state').textContent='WebRTC · '+live.videoWidth+' × '+live.videoHeight+' · '+token.fps+' FPS';
   }
   token.frameHandle=live.requestVideoFrameCallback(onFrame);
  };
  if(live.requestVideoFrameCallback)token.frameHandle=live.requestVideoFrameCallback(onFrame);
  token.monitor=setInterval(()=>{
   if(!valid())return;
   if(document.hidden){last=performance.now();return}
   if(!live.requestVideoFrameCallback&&token.showRTC&&live.currentTime!==lastMedia){
    lastMedia=live.currentTime;token.drawn=last=performance.now();
   }
   if(performance.now()-last>6000)fallback(token);
  },1000);
  await pc.setRemoteDescription({type:'offer',sdp:offer.slice(32)});
  if(!valid())return;
  await pc.setLocalDescription(await pc.createAnswer());
  if(valid())await signal(token,'D'+pc.localDescription.sdp);
 }catch(e){if(controller===token&&token.rtcId)fallback(token)}
}
)HTML"
R"HTML(function resizeVideo(){
 const ratio=window.devicePixelRatio||1;
 live.style.width=nativeSize?live.videoWidth/ratio+'px':'';
 live.style.height=nativeSize?live.videoHeight/ratio+'px':'';
 canvas.style.width=nativeSize?canvas.width/ratio+'px':'';
 canvas.style.height=nativeSize?canvas.height/ratio+'px':'';
 $('zoom').textContent=nativeSize?'适应窗口':'原始像素';
}
$('zoom').onclick=()=>{nativeSize=!nativeSize;resizeVideo()};
window.addEventListener('resize',resizeVideo);
// Compare monotonic clocks, independent of either device's wall-clock settings.
async function syncClock(token){
 const samples=[];
 while(controller===token){
  const probe=new AbortController(), cancel=()=>probe.abort();
  token.signal.addEventListener('abort',cancel,{once:true});
  const timeout=setTimeout(cancel,2500);
  try{
   const start=performance.now();
   const resp=await fetch('/clock',{headers:{'X-DeskConnect':'clock'},cache:'no-store',signal:probe.signal});
   const stamp=Number(await resp.text()), finish=performance.now();
   if(resp.ok&&Number.isFinite(stamp)&&controller===token){
    samples.push({rtt:finish-start,offset:(start+finish)/2-stamp});
    if(samples.length>5)samples.shift();
    token.offset=samples.reduce((a,b)=>a.rtt<b.rtt?a:b).offset;
    token.synced=finish;
   }
  }catch(e){}finally{clearTimeout(timeout);token.signal.removeEventListener('abort',cancel)}
  if(controller!==token)return;
  await new Promise(resolve=>setTimeout(resolve,samples.length>0&&samples.length<3?300:3000));
 }
}
function updateLatency(token){
 const now=performance.now();
 const ms=token.drawn-token.capture-token.offset;
 $('latency').textContent=(!token.drawn||now-token.drawn>3000)?'等待画面':
  token.showRTC&&!Number.isFinite(ms)?'实时播放':
  (!Number.isFinite(ms)||now-token.synced>12000)?'延时测量中':'延时约 '+Math.max(0,Math.round(ms))+' ms';
}
async function render(token){
 if(drawing)return;
 drawing=true;
 try{
  while(latest && controller===token){
   const {bytes,stamp}=latest;const blob=new Blob([bytes],{type:'image/jpeg'});latest=null;
   let bitmap,url;
   try{
    if(window.createImageBitmap)bitmap=await createImageBitmap(blob);
    else{url=URL.createObjectURL(blob);bitmap=new Image();bitmap.src=url;await bitmap.decode()}
    if(controller!==token||token.showRTC)return;
    if(canvas.width!==bitmap.width||canvas.height!==bitmap.height){canvas.width=bitmap.width;canvas.height=bitmap.height;resizeVideo()}
    ctx.drawImage(bitmap,0,0);
    token.drawn=performance.now();token.capture=stamp;
    if(!token.firstFrame){token.firstFrame=true;updateLatency(token)}
    if(!token.fpsStart){token.fpsStart=token.drawn;token.frames=0}
    else token.frames++;
    if(token.drawn-token.fpsStart>=1000){
     token.fps=Math.round(token.frames*1000/(token.drawn-token.fpsStart));token.frames=0;token.fpsStart=token.drawn;
    }
    $('state').textContent='JPEG · '+bitmap.width+' × '+bitmap.height+(token.fps?' · '+token.fps+' FPS':'');
   }finally{if(bitmap&&bitmap.close)bitmap.close();if(url)URL.revokeObjectURL(url)}
  }
 }catch(e){if(controller===token)end('画面解码失败')}finally{drawing=false}
}
function play(data){
 if(!audio||audio.state!=='running'||data.length%4)return;
 const frames=data.length/4, pcm=new DataView(data.buffer,data.byteOffset,data.length);
 if(nextTime>audio.currentTime+.35)return;
 const buf=audio.createBuffer(2,frames,48000);
 for(let c=0;c<2;c++){
  const dst=buf.getChannelData(c);
  for(let i=0;i<frames;i++)dst[i]=pcm.getInt16(i*4+c*2,true)/32768;
 }
 const src=audio.createBufferSource();src.buffer=buf;src.connect(audio.destination);
 nextTime=Math.max(audio.currentTime+.035,nextTime);src.start(nextTime);nextTime+=buf.duration;
}
function silent(){
 if(controller&&controller.audioSource){controller.audioSource.disconnect();controller.audioSource=null}
 if(audio)audio.close();audio=null;nextTime=0;$('sound').textContent='开启声音'}
let soundState=-1;
function soundStatus(value){
 if(value===soundState)return;
 soundState=value;
 silent();
 $('sound').disabled=value!==1;
 $('sound').textContent=['共享方未开声音','开启声音','共享方采集失败','共享方已静音'][value]||'等待声音状态';
}
function end(message){
 if(controller){clearInterval(controller.refresh);controller.abort();stopRTC(controller)}
 $('latency').hidden=true;controller=null;soundStatus(-1);latest=null;
 canvas.width=1;$('viewport').hidden=true;nativeSize=false;resizeVideo();$('bar').hidden=true;$('entry').hidden=false;
 $('msg').textContent=message;$('go').disabled=false;$('state').textContent='仅观看';
}
$('leave').onclick=()=>end('已退出观看');
window.addEventListener('pagehide',()=>end(''));
$('sound').onclick=async()=>{
 if(soundState!==1)return;
 if(audio&&audio.state==='running'){silent();return}
 const Context=window.AudioContext||window.webkitAudioContext;
 if(!Context){$('sound').textContent='请用系统浏览器开启声音';return}
 let ctx;
 try{
  ctx=audio=audio||new Context();
  const update=()=>{
   if(ctx===audio)$('sound').textContent=ctx.state==='running'?'静音':'点击恢复声音';
  };
  ctx.onstatechange=update;update();
  await ctx.resume();if(ctx===audio)connectAudio(controller);update();
 }catch(e){
  if(ctx&&ctx!==audio)return;
  silent();$('sound').textContent='播放失败，点此重试';
 }
};
$('full').onclick=async()=>{
 try{
  if(document.fullscreenElement)await document.exitFullscreen();
  else if($('page').requestFullscreen)await $('page').requestFullscreen();
  else document.querySelector('header').hidden=!document.querySelector('header').hidden;
 }catch(e){document.querySelector('header').hidden=!document.querySelector('header').hidden}
};
document.onfullscreenchange=()=>{$('full').textContent=document.fullscreenElement?'退出全屏':'全屏'};
$('join').onsubmit=event=>{event.preventDefault();watch($('code').value,false)};
async function watch(credential,invited){
 if(controller)return;
 const token=controller=new AbortController();$('go').disabled=true;$('msg').textContent='正在连接…';
 try{
  const resp=await fetch('/watch',{method:'POST',headers:{'X-DeskConnect':'view','X-DeskConnect-RTC':window.RTCPeerConnection?'1':'0'},body:credential,signal:token.signal,cache:'no-store'});
  if(controller!==token)return;
  if(!resp.ok){end(({401:invited?'链接已失效，请输入本次访问码':'访问码错误',403:'此设备本次无法加入',429:'请一分钟后重试',503:'观看人数已满'})[resp.status]||'连接失败');return}
  $('code').value='';$('entry').hidden=true;$('viewport').hidden=false;$('bar').hidden=false;$('state').textContent='正在等待画面';
  let stamp;
  $('latency').hidden=false;updateLatency(token);syncClock(token);
  token.refresh=setInterval(()=>updateLatency(token),500);
  const reader=resp.body.getReader();const header=new Uint8Array(5);
  let used=0,data=null,offset=0;
  for(;;){
   const {done,value}=await reader.read();if(done||controller!==token)break;
   // Fill one packet in place even when the browser delivers many small chunks.
   for(let i=0;i<value.length;){
    if(used<5){
     const n=Math.min(5-used,value.length-i);
     header.set(value.subarray(i,i+n),used);used+=n;i+=n;
     if(used<5)continue;
     const size=new DataView(header.buffer).getUint32(1);
     if(!size||size>8388608)throw Error();
     data=new Uint8Array(size);offset=0;
    }
    const n=Math.min(data.length-offset,value.length-i);
    data.set(value.subarray(i,i+n),offset);offset+=n;i+=n;
    if(offset!==data.length)continue;
    if(header[0]===84)stamp=Number(new TextDecoder().decode(data));
    else if(header[0]===79)negotiate(token,new TextDecoder().decode(data));
    else if(header[0]===66)fallback(token,false);
    else if(header[0]===70&&!token.showRTC){latest={bytes:data,stamp};stamp=undefined;render(token)}
    else if(header[0]===65)play(data);
    else if(header[0]===83)soundStatus(data[0]);
    used=0;data=null;
   }
  }
 }catch(e){}
 if(controller===token)end('共享已结束或连接中断');
}
function openInvitation(){
 const match=/^#join=([a-f0-9]{32})$/.exec(location.hash);
 if(!match)return;
 history.replaceState(null,'',location.pathname);
 watch(match[1],true);
}
window.addEventListener('hashchange',openInvitation);
openInvitation();
</script></body></html>)HTML";
