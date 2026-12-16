// Test only (#2079): opens every vector's encrypted page in an iframe, as a recipient would,
// and checks what the pinned viewer shows and lets them download. Results go to /result.
"use strict";
(async()=>{
 const results=[];const note=(id,check,ok,detail)=>results.push({id,check,ok:!!ok,detail:detail===undefined?"":String(detail)});
 const hex=b=>[...new Uint8Array(b)].map(x=>x.toString(16).padStart(2,"0")).join("");
 const unhex=h=>new Uint8Array((h.match(/../g)||[]).map(x=>parseInt(x,16)));
 const sha=async b=>hex(await crypto.subtle.digest("SHA-256",b));
 const b64=b=>{let s="";for(let i=0;i<b.length;i+=32768)s+=String.fromCharCode.apply(null,b.subarray(i,i+32768));return btoa(s)};
 const frag=k=>"v1."+b64(k).replace(/\+/g,"-").replace(/\//g,"_").replace(/=+$/,"");
 const content=c=>{if("text" in c)return new TextEncoder().encode(c.text);if("hex" in c)return unhex(c.hex);
  const n=c.pattern,o=new Uint8Array(n);for(let i=0;i<n;i++)o[i]=(i*31+7)%251;return o};
 const sleep=ms=>new Promise(r=>setTimeout(r,ms));
 const frame=document.getElementById("frame");
 async function load(url,until,tries=1200){
  // Only the page asked for counts: on a slow machine the previous page can still be in the frame.
  const want=new URL(url,location.href).pathname;
  frame.src="about:blank";
  for(let i=0;i<100;i++){await sleep(20);const d=frame.contentDocument;if(d&&d.URL==="about:blank")break}
  frame.src=url;
  for(let i=0;i<tries;i++){await sleep(100);const d=frame.contentDocument;if(!d||d.URL==="about:blank"||new URL(d.URL).pathname!==want||d.readyState==="loading")continue;
   const st=d.documentElement.dataset.state,ask=d.getElementById("ask");
   if(until?until(d):st||(ask&&!ask.hidden))return d}
  return frame.contentDocument;
 }
 async function waitState(d){for(let i=0;i<1200;i++){if(d.documentElement.dataset.state)return d.documentElement.dataset.state;const a=d.getElementById("ask");if(a&&!a.hidden)return "ask";await sleep(100)}return "timeout"}
 async function submit(d,pass){d.getElementById("pass").value=pass;d.getElementById("ask").requestSubmit();await sleep(200)}
 async function downloaded(d){const a=d.getElementById("save");if(!a||a.hidden)return null;const r=await fetch(a.href);return {sha:await sha(await r.arrayBuffer()),type:r.headers.get("Content-Type")||"",name:a.download}}
 const status=d=>d.getElementById("status").textContent;
 try{
  const doc=await (await fetch("/vectors.json")).json();
  for(const v of doc.vectors){
   const file=content(v.content),want=await sha(file),key=unhex(v.link);
   const c=await EncryptRef.encrypt(file,{name:v.name,type:v.type},key,unhex(v.salt),unhex(v.noncePrefix),v.passphrase,v.iterations);
   note(v.id,"reference encrypt equals C++",await sha(c)===v.containerSha256,await sha(c));
   if(!v.container)await fetch("/container/"+v.id,{method:"POST",body:b64(c)});
   const forms=v.id==="multi"||v.id==="passphrase"?["page","split"]:["page"];
   for(const form of forms){
    let d=await load("/"+form+"/"+v.id+".html#"+frag(key));
    if(v.passphrase){
     note(v.id,form+": asks for the passphrase",await waitState(d)==="ask");
     await submit(d,"wrong passphrase");
     note(v.id,form+": wrong passphrase",await waitState(d)==="ask"&&status(d)==="That passphrase doesn't open this link.",status(d));
     await submit(d,v.passphrase.normalize("NFD"));
    }
    const st=await waitState(d);note(v.id,form+": opens",st==="open",st+" "+status(d));
    if(st!=="open")continue;
    const got=await downloaded(d);note(v.id,form+": download is the file",got&&got.sha===want,got&&got.sha);
    note(v.id,form+": download name",got&&got.name===v.name,got&&got.name);
    note(v.id,form+": name shown",d.getElementById("name").textContent===v.name);
    const view=d.getElementById("view");
    if(v.type==="text/plain")note(v.id,form+": text shown",view.querySelector("pre")&&await sha(new TextEncoder().encode(view.querySelector("pre").textContent))===want);
    if(v.type.startsWith("image/")){const img=view.querySelector("img");for(let i=0;i<50&&img&&!img.complete;i++)await sleep(100);note(v.id,form+": image shown",img&&img.naturalWidth>0,img&&img.naturalWidth)}
    if(v.type==="text/html")note(v.id,form+": HTML only downloads",!view.children.length&&got&&got.type==="application/octet-stream",got&&got.type);
    if(v.type==="application/octet-stream")note(v.id,form+": other files only download",!view.children.length);
   }
  }
  // A changed key, a key left out, a changed byte of the data and a changed viewer.
  const h=doc.vectors.find(v=>v.id==="hello"),k=unhex(h.link);k[3]^=1;
  let d=await load("/page/hello.html#"+frag(k));await waitState(d);note("hello","wrong key",status(d)==="This link is incomplete or damaged.",status(d));
  d=await load("/page/hello.html");await waitState(d);note("hello","missing key",status(d).startsWith("This link is missing its key."),status(d));
  d=await load("/tampered/hello.html#"+frag(unhex(h.link)));await waitState(d);note("hello","changed data",status(d)==="This link is incomplete or damaged.",status(d));
  // Too large for the browser to read back: Save to file writes the file, or a plain message without a save picker.
  const m=doc.vectors.find(v=>v.id==="multi"),mf=frag(unhex(m.link)),mwant=await sha(content(m.content));
  d=await load("/large/multi.html#"+mf);let st=await waitState(d);const sf=d.getElementById("savefile");
  note("multi","too large: offers Save to file",st==="open"&&!sf.hidden&&d.getElementById("save").hidden&&!d.getElementById("view").children.length
   &&status(d)==="This file is too large for this browser to show. Select Save to file to save it.",st+" "+status(d));
  sf.click();for(let i=0;i<100&&status(d)!=="Saved.";i++)await sleep(100);
  const w=frame.contentWindow;
  note("multi","too large: saved file is the file",status(d)==="Saved."&&w.saved&&await sha(w.saved)===mwant,status(d));
  note("multi","too large: saved name",w.savedName===m.name,w.savedName);
  d=await load("/large-nosave/multi.html#"+mf);st=await waitState(d);
  note("multi","too large without a save picker",st==="open"&&d.getElementById("savefile").hidden&&d.getElementById("save").hidden
   &&status(d)==="This file is too large for this browser. Open the link in Firefox, or use putgd-cli open.",st+" "+status(d));
  d=await load("/split-missing/multi.html#"+frag(unhex(doc.vectors.find(v=>v.id==="multi").link)));await waitState(d);note("multi","split without its data",status(d)==="The encrypted file isn't at this address any more.",status(d));
  // Pages (#2179), encrypted and plain: every item in order, captions as text, the number alone
  // without a caption, Download for each, and nothing rendered as HTML.
  const settle=async img=>{for(let i=0;i<50&&img&&!(img.complete&&img.naturalWidth);i++)await sleep(100)};
  for(const v of doc.pages||[]){
   const files=v.items.map(it=>content(it.content)),form=v.encrypt?"encrypted":"plain";
   const url="/pageform/"+v.id+".html#"+(v.encrypt?frag(unhex(v.link)):"v1.ignored");
   // The first screen loads even when the observer never calls back (a reader that renders the
   // page once); every other item loads as it comes near, below.
   // A one-shot reader at its worst: no observer callback and no blob read ever settles. The first screen's
   // images still have their sources, so nothing on the way to them waits.
   {const o=await load("/pageform-stalled/"+v.id+".html#"+(v.encrypt?frag(unhex(v.link)):""),x=>x.querySelector("#items>li"),100);await sleep(300);
    const imgs=o?[...o.querySelectorAll("#items>li img")]:[];
    note(v.id,form+": first screen gets its sources with every blob read stalled",imgs.length>0&&imgs.every(x=>(x.getAttribute("src")||"").startsWith("blob:")),imgs.length+" "+imgs.map(x=>!!x.getAttribute("src")).join())}
   {const n=await load("/pageform-noobserver/"+v.id+".html#"+(v.encrypt?frag(unhex(v.link)):""));const ns=await waitState(n);
    const first=n.querySelector("#items>li img"),text=n.querySelector("#items>li pre");await settle(first);
    for(let j=0;j<50&&text&&text.textContent==="";j++)await sleep(100);
    note(v.id,form+": first screen loads without the observer",ns==="open"&&first&&first.naturalWidth>0&&text&&text.textContent.length>0,ns+" "+(first&&first.naturalWidth));}
   let d=await load(url),st=await waitState(d);note(v.id,form+" page opens",st==="open",st+" "+status(d));
   if(st!=="open")continue;
   const li=[...d.querySelectorAll("#items>li")];
   note(v.id,form+": every item, in order",li.length===v.items.length,li.length);
   note(v.id,form+": title",d.getElementById("name").textContent===(v.title||"put.gd album")&&d.title===(v.title||"put.gd album"),d.getElementById("name").textContent);
   note(v.id,form+": item count in the header",d.getElementById("size").textContent.startsWith(v.items.length+" items · "),d.getElementById("size").textContent);
   note(v.id,form+": footer",d.getElementById("foot").textContent===(v.encrypt?"Encrypted with put.gd. Decrypted in this browser.":"Shared with put.gd."),d.getElementById("foot").textContent);
   for(let i=0;i<li.length&&i<v.items.length;i++){
    const it=v.items[i],fig=li[i].querySelector("figure"),cap=fig.querySelector("figcaption");
    li[i].scrollIntoView();
    if(it.caption)note(v.id,form+": item "+(i+1)+" caption is text",cap&&cap.textContent===it.caption&&cap.childElementCount===0,cap&&cap.innerHTML);
    else note(v.id,form+": item "+(i+1)+" shows its number only",!cap&&fig.querySelector(".num").textContent===(i+1)+"."&&!fig.textContent.replace("Download "+it.name,"").includes(it.name),fig.textContent);
    const a=fig.querySelector("a[download]");
    const got=a&&await (await fetch(a.href)).arrayBuffer();
    note(v.id,form+": item "+(i+1)+" downloads as itself",a&&a.download===it.name&&await sha(got)===await sha(files[i]),a&&a.download);
    const type=it.type;
    if(type.startsWith("image/")){const img=fig.querySelector("img");await settle(img);note(v.id,form+": item "+(i+1)+" image shown",img&&img.naturalWidth>0&&img.alt==="",img&&img.naturalWidth)}
    if(type==="text/plain"){const pre=fig.querySelector("pre");for(let j=0;j<50&&pre&&pre.textContent==="";j++)await sleep(100);
     note(v.id,form+": item "+(i+1)+" text shown",pre&&pre.textContent===new TextDecoder().decode(files[i]))}
    if(type==="text/html"||type==="application/octet-stream")note(v.id,form+": item "+(i+1)+" only downloads",fig.querySelector(".card")&&!fig.querySelector("iframe,img,pre,video")&&fig.querySelectorAll("a[download]").length===1);
   }
   await sleep(300);note(v.id,form+": no caption or item ran",frame.contentWindow.pwned===undefined&&window.pwned===undefined,frame.contentWindow.pwned);
   // One item the browser can't read back: it offers Save to file (or says what to use), the others still show.
   const k=v.items.findIndex(it=>content(it.content).length===3001);
   d=await load("/pageform-one/"+v.id+".html#"+(v.encrypt?frag(unhex(v.link)):""));st=await waitState(d);
   const blocks=[...d.querySelectorAll("#items>li")],bad=blocks[k],sf=bad&&bad.querySelector("button.savefile");
   note(v.id,form+": unreadable item offers Save to file",st==="open"&&sf&&!bad.querySelector("a[download]")&&bad.textContent.includes("This browser can't show this item. Select Save to file to save it."),st+" "+(bad&&bad.textContent));
   const img=blocks[0]&&blocks[0].querySelector("img");if(blocks[0])blocks[0].scrollIntoView();await settle(img);
   note(v.id,form+": the other items still show",img&&img.naturalWidth>0&&blocks.filter(b=>b.querySelector("a[download]")).length===v.items.length-1);
   if(sf){sf.click();const w=frame.contentWindow;for(let i=0;i<100&&!w.saved;i++)await sleep(100);
    note(v.id,form+": Save to file writes that item",w.saved&&await sha(w.saved)===await sha(files[k])&&w.savedName===v.items[k].name,w.savedName)}
   // The image the browser can't read back: its picture comes off and Save to file takes its place; the page opens.
   {const g=v.items.findIndex(it=>it.type==="image/png");
    const x=await load("/pageform-oneimage/"+v.id+".html#"+(v.encrypt?frag(unhex(v.link)):""));const xs=await waitState(x);
    const gb=x.querySelectorAll("#items>li")[g];
    note(v.id,form+": unreadable image offers Save to file",xs==="open"&&gb&&gb.querySelector("button.savefile")&&!gb.querySelector("img,a[download]"),xs+" "+(gb&&gb.textContent))}
   // A first-screen text item that fails read-back while its text is still being read: only Save to file
   // stays, with no late "Select Download" note from the read that fails after.
   {const t=v.items.findIndex(it=>it.type==="text/plain");
    const x=await load("/pageform-textlate/"+v.id+".html#"+(v.encrypt?frag(unhex(v.link)):""));const xs=await waitState(x);await sleep(800);
    const tb=x.querySelectorAll("#items>li")[t];
    note(v.id,form+": text item retracted mid-read keeps only Save to file",xs==="open"&&tb&&tb.querySelector("button.savefile")&&!tb.querySelector("pre")
     &&tb.querySelectorAll(".note").length===1&&!tb.textContent.includes("Select Download"),xs+" "+(tb&&tb.textContent))}
   d=await load("/pageform-one-nosave/"+v.id+".html#"+(v.encrypt?frag(unhex(v.link)):""));st=await waitState(d);
   const nb=d.querySelectorAll("#items>li")[k];
   note(v.id,form+": unreadable item without a save picker",st==="open"&&nb&&!nb.querySelector("button")&&nb.textContent.includes("This browser can't show this item. Open the link in Firefox, or use putgd-cli open."),nb&&nb.textContent);
  }
  // A manifest that isn't put.gd's exact bytes opens nothing, as putgd-cli open refuses it.
  d=await load("/pagespaced/plainpage.html");st=await waitState(d);
  note("plainpage","manifest not in put.gd's byte form",st==="failed"&&status(d)==="This album is damaged."&&!d.querySelector("#items>li"),st+" "+status(d));
  // The plain form shows only pages: a single file in it opens nothing.
  d=await load("/plainfile/hello.html");st=await waitState(d);
  note("hello","plain form that isn't a page",st==="failed"&&status(d)==="This link is incomplete or damaged."&&!d.getElementById("save").href,st+" "+status(d));
  // A large page on a slow link: while its data downloads it says it's opening, never that it didn't load,
  // and it opens once the rest arrives. A page cut short, or whose script never runs, says it didn't load completely.
  const cut="This page didn't load completely. Ask the sender for the link again.";
  {frame.src="about:blank";for(let i=0;i<100;i++){await sleep(20);const x=frame.contentDocument;if(x&&x.URL==="about:blank")break}
   frame.src="/pageslow/plainpage.html";let s=null;
   for(let i=0;i<200&&!s;i++){await sleep(100);const x=frame.contentDocument;if(x&&x.URL!=="about:blank"&&new URL(x.URL).pathname==="/pageslow/plainpage.html"&&x.getElementById("status")&&status(x))s=x}
   await sleep(500);
   const shown=s?s.body.innerText:"";
   note("plainpage","slow link: says it's opening while the data downloads",s&&s.readyState==="loading"&&status(s)==="Opening\u2026"&&!shown.includes("didn't load"),s&&s.readyState+" "+JSON.stringify(shown));
   await fetch("/release",{method:"POST"});const ss=s?await waitState(s):"none";
   note("plainpage","slow link: opens once the data is in",ss==="open"&&!s.body.innerText.includes("didn't load"),ss+" "+(s&&status(s)))}
  d=await load("/pagecut/plainpage.html");st=await waitState(d);
  note("plainpage","cut short: says it didn't load completely",st==="failed"&&status(d)===cut&&d.getElementById("status").className==="bad"&&!d.querySelector("#items>li"),st+" "+status(d));
  d=await load("/pagenoscript/plainpage.html",x=>x.readyState==="complete",100);await sleep(300);
  {const late=d.getElementById("late");
   note("plainpage","script never ran: says it didn't load completely",!d.documentElement.dataset.state&&late&&late.getClientRects().length>0&&late.textContent===cut&&status(d)==="",d.body.innerText)}
 }catch(e){note("harness","ran",false,e&&e.stack||e)}
 await fetch("/result",{method:"POST",body:JSON.stringify({userAgent:navigator.userAgent,results})});
})();
