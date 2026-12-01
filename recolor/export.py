# Exports DDColor-Tiny at fixed sizes, FP32 and FP16 (float32 in and out).
import sys, json, os, torch, onnx
R=os.environ.get('RECOLOR_DIR',os.path.dirname(os.path.abspath(__file__))+'/work'); sys.path.insert(0,R+'/third_party/DDColor')
from ddcolor.model import DDColor
from onnxconverter_common import float16
cfg=json.load(open(R+'/model/config.json'))
sd=torch.load(R+'/model/pytorch_model.bin',map_location='cpu',weights_only=True); sd=sd.get('params',sd)
torch.set_num_threads(4)
for size,batch in [(256,1),(256,2),(384,1),(384,2),(512,1),(512,2)]:
    c=dict(cfg); c['input_size']=[size,size]; m=DDColor(**c); r=m.load_state_dict(sd,strict=False); m.eval()
    print(size,batch,'missing',len(r.missing_keys),'unexpected',len(r.unexpected_keys),'params %.1fM'%(sum(p.numel() for p in m.parameters())/1e6),flush=True)
    f=f'{R}/model/ddcolor-tiny-{size}-b{batch}.onnx'
    with torch.no_grad(): torch.onnx.export(m,(torch.rand(batch,3,size,size),),f,opset_version=17,input_names=['input'],output_names=['output'],dynamo=False)
    mo=onnx.load(f); onnx.checker.check_model(mo)
    onnx.save(float16.convert_float_to_float16(mo,keep_io_types=True),f.replace('.onnx','-fp16.onnx'))
