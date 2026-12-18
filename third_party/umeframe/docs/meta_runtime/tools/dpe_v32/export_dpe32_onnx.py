#!/usr/bin/env python3
"""Export the rebuilt DPEV32MG (dpe_v32.py) to ONNX with the umetrack backend's I/O contract:
  fwdpe_1view / fwdpe_2view: images [B,V,96,96], xf_view [B,V,4,4], xf_canon [B,4,4] (V=2), mem_in [B,18,4,4], xf_mem [B,4,4],
                             skel_axes/skel_rest [B,22,3] -> joint_angles, wrist_pts, sigmas, mem_out, hand_existence
  fwdpe_scale: 2-view, no skeleton -> scale [B];   *_int8: image encoder as QDQ at Meta's scales with Meta's int8
  weights (per channel) for ORT's int8 kernels; stage 4 / projection stay float (16-bit activations on the Quest).

  export_dpe32_onnx.py --pte DPEV32MG.pte --ctx v32 <out_dir>   [--params head32_params.pt to use fitted head biases]
  (--ctx v32 -> v32_d0.ctx, v32_d1.ctx from boltnn_extract_ctx.py). The outputs hold Meta's weights: keep them private.
  Drop-in for the backend's umetrack_model = meta / meta_int8. --mg-features adds an output mv_img_features [hands,128]
  for the microgesture model (mg_v32/); the other outputs are unchanged."""
import os, sys, argparse, numpy as np, torch, torch.nn as nn, torch.nn.functional as Fn
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dpe_v32 as V32
from dpe_v32 import DPE32
ORDER=['stem']+[f'{b}{c}' for b in V32.CH for c in (('c1','c2','ds') if b+'ds' in [n for _,n in V32.ORDER] else ('c1','c2'))]+['proj']
class QEnc(nn.Module):
    def __init__(s,e,quant): super().__init__(); s.e=e; s.q=quant
    def fq(s,x,sc,zp): return torch.fake_quantize_per_tensor_affine(x,float(sc),int(zp),0,255) if s.q else x
    def conv(s,n,x,pad,relu,q8=True):
        w,b,st,so,zo=s.e.P[n]; y=Fn.conv2d(x,w,b,stride=st,padding=pad)
        if relu: y=Fn.relu(y)
        return s.fq(y,so,zo) if q8 else y
    def forward(s,img):
        x=s.fq(img,1/255.,0)
        x=Fn.max_pool2d(s.conv('stem',x,1,True),2); x=s.fq(x,V32.POOL,0)
        for blk in V32.CH:
            y=s.conv(blk+'c2',s.conv(blk+'c1',x,1,True),1,False)
            r=s.conv(blk+'ds',x,0,False) if blk+'ds' in s.e.P else x
            x=Fn.relu(y+r); x=s.fq(x,V32.ADD_OUT[blk],0)
        return s.conv('proj',x,0,False,q8=False)
class Net(nn.Module):
    def __init__(s,d,quant,scale=False): super().__init__(); s.d=d; s.qe=QEnc(d.enc,quant); s.scale=scale
    def forward(s,*a):
        enc=s.d.enc; s.d.enc=s.qe
        try: o=s.d(*a)
        finally: s.d.enc=enc
        return torch.exp(o) if s.scale else o
def int8_weights(path,e):
    import onnx
    from onnx import helper, numpy_helper
    m=onnx.load(path); g=m.graph; const={n.output[0]:n for n in g.node if n.op_type=='Constant'}
    inits={i.name:i for i in g.initializer}
    convs=[n for n in g.node if n.op_type=='Conv' and n.name.startswith('/d/enc/')] or [n for n in g.node if n.op_type=='Conv'][:len(ORDER)]
    assert len(convs)==len(ORDER),(len(convs),len(ORDER))
    newn=[]
    for n,name in zip(convs,ORDER):
        if name=='proj': continue          # 16-bit activations on the Quest: keep float
        Q=e.Q[name]; q=Q['q'].astype(np.int8); k=Q['m']*2.0**-9; si,so,zo=Q['s_in'],Q['s_out'],Q['zp_out']
        sw=(k*so/si).astype(np.float32)                      # per-channel weight scale
        bq=np.round(Q['b']-zo/k).astype(np.int32); bs=(si*sw).astype(np.float32)
        for nm,arr,sc,z in ((name+'_wq',q,sw,np.zeros(len(sw),np.int8)),(name+'_bq',bq,bs,np.zeros(len(sw),np.int32))):
            g.initializer.extend([numpy_helper.from_array(arr,nm),numpy_helper.from_array(sc,nm+'_s'),numpy_helper.from_array(z,nm+'_z')])
            newn.append(helper.make_node('DequantizeLinear',[nm,nm+'_s',nm+'_z'],[nm+'_dq'],name=nm+'_DQ',axis=0))
        n.input[1]=name+'_wq_dq'; n.input[2]=name+'_bq_dq'
    nodes=newn+list(g.node); used={i for n in nodes for i in n.input}
    nodes=[n for n in nodes if not (n.op_type=='Constant' and n.output[0] not in used)]
    del g.node[:]; g.node.extend(nodes)
    for i in list(g.initializer):
        if i.name not in used: g.initializer.remove(i)
    onnx.checker.check_model(m); onnx.save(m,path); return len(ORDER)-1
def main(out,mk,mg=False):
    os.makedirs(out,exist_ok=True)
    names=["images","xf_view","xf_canon","mem_in","xf_mem","skel_axes","skel_rest"]; outs=["joint_angles","wrist_pts","sigmas","mem_out","hand_existence"]+(["mv_img_features"] if mg else [])
    for quant in (False,True):
        sfx='_int8' if quant else ''
        for V in (1,2):
            d=mk(views=V,mg_features=mg).eval(); net=Net(d,quant).eval(); B=2
            args=(torch.rand(B,V,96,96),torch.eye(4).repeat(B,V,1,1),torch.eye(4).repeat(B,1,1),torch.zeros(B,18,4,4),torch.eye(4).repeat(B,1,1),torch.rand(B,22,3),torch.rand(B,22,3))
            p=f'{out}/fwdpe_{V}view{sfx}.onnx'
            torch.onnx.export(net,args,p,input_names=names,output_names=outs,dynamic_axes={n:{0:'hands'} for n in names+outs},opset_version=17,dynamo=False)
            print('wrote',p,(f'{int8_weights(p,d.enc)} int8 convs' if quant else ''))
        d=mk(views=2,scale_head=True).eval(); net=Net(d,quant,scale=True).eval(); B=2
        args=(torch.rand(B,2,96,96),torch.eye(4).repeat(B,2,1,1),torch.eye(4).repeat(B,1,1),torch.zeros(B,18,4,4),torch.eye(4).repeat(B,1,1))
        p=f'{out}/fwdpe_scale{sfx}.onnx'
        torch.onnx.export(net,args,p,input_names=names[:5],output_names=['scale'],dynamic_axes={n:{0:'hands'} for n in names[:5]+['scale']},opset_version=17,dynamo=False)
        if quant: int8_weights(p,d.enc)
        print('wrote',p)
if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out'); ap.add_argument('--pte',required=True); ap.add_argument('--ctx',required=True,help='prefix of the _d0/_d1 .ctx files')
    ap.add_argument('--params',help='optional fitted head32_params.pt (default: head biases computed from the context)')
    ap.add_argument('--mg-features',action='store_true',help='add a mv_img_features [hands,128] output (microgesture input)')
    a=ap.parse_args()
    mk=lambda **kw: DPE32(a.pte,a.ctx+'_d0.ctx',a.ctx+'_d1.ctx',a.params,**kw)
    with torch.no_grad(): main(a.out,mk,a.mg_features)
