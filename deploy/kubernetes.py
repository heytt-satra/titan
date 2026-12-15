"""Emit Kubernetes JSON documents to stdout. Never contacts a cluster."""
import json
import os

image = os.environ.get("TITAN_IMAGE","titan:local")
namespace = "titan"
def emit(kind,name,spec,api="v1"):
    resource = dict(apiVersion=api,kind=kind,metadata=dict(name=name,namespace=namespace),spec=spec)
    print("---")
    print(json.dumps(resource,indent=2))

def labels(role):
    return {"app.kubernetes.io/name":"titan","app.kubernetes.io/component":role}

def group(role):
    return dict(matchLabels=labels(role))

def secret(key):
    return dict(name=key,valueFrom=dict(secretKeyRef=dict(name="titan-keys",key=key)))

def endpoints(role,n):
    return ",".join(f"{role}-{i}.{role}:50051" for i in range(n))

for role,n in [("meta",3),("disk",7),("gateway",1)]:
    gateway = role=="gateway"
    port = 9000 if gateway else 50051
    service=dict(selector=labels(role),ports=[dict(name="http" if gateway else "grpc",port=port)])
    if not gateway: service.update(clusterIP="None",publishNotReadyAddresses=True)
    emit("Service",role,service)
    env=[secret("TITAN_CLUSTER_KEY")]
    if role!="disk": env.append(dict(name="META",value=endpoints("meta",3)))
    if role=="meta":
        env += [dict(name="POD_NAME",valueFrom=dict(fieldRef=dict(fieldPath="metadata.name"))),
                dict(name="NODE_ID",value="$(POD_NAME).meta:50051")]
    if gateway:
        env += [secret("ACCESS_KEY"),secret("SECRET_KEY"),dict(name="DISKS",value=endpoints("disk",7))]
    container=dict(name=role,image=image,imagePullPolicy="IfNotPresent",command=["titan-"+role],env=env,
        ports=[dict(containerPort=port)],
        securityContext=dict(allowPrivilegeEscalation=False,readOnlyRootFilesystem=True,capabilities=dict(drop=["ALL"])),
        resources=dict(requests=dict(cpu="100m",memory="128Mi"),limits=dict(memory="3Gi" if gateway else "1Gi")))
    if gateway:
        container.update(readinessProbe=dict(httpGet=dict(path="/readyz",port=port),timeoutSeconds=5),
                         livenessProbe=dict(httpGet=dict(path="/healthz",port=port),failureThreshold=6))
    else:
        container.update(readinessProbe=dict(tcpSocket=dict(port=port)),volumeMounts=[dict(name="data",mountPath="/data")])
    pod=dict(automountServiceAccountToken=False,containers=[container],terminationGracePeriodSeconds=20,
        securityContext=dict(runAsNonRoot=True,runAsUser=10001,runAsGroup=10001,fsGroup=10001,seccompProfile=dict(type="RuntimeDefault")),
        topologySpreadConstraints=[dict(maxSkew=1,topologyKey="kubernetes.io/hostname",whenUnsatisfiable="ScheduleAnyway",labelSelector=group(role))])
    spec=dict(replicas=n,selector=group(role),template=dict(metadata=dict(labels=labels(role)),spec=pod))
    if not gateway:
        claim=dict(metadata=dict(name="data"),spec=dict(accessModes=["ReadWriteOnce"],resources=dict(requests=dict(storage="2Gi"))))
        spec.update(serviceName=role,podManagementPolicy="Parallel",volumeClaimTemplates=[claim])
        emit("PodDisruptionBudget",role,dict(maxUnavailable=1,selector=group(role)),"policy/v1")
    emit("Deployment" if gateway else "StatefulSet",role,spec,"apps/v1")
    sources = ["gateway","meta"] if role=="meta" else ["gateway"] if role=="disk" else ["client"]
    rule={"from":[dict(podSelector=group(src)) for src in sources],"ports":[dict(protocol="TCP",port=port)]}
    emit("NetworkPolicy",role,dict(podSelector=group(role),policyTypes=["Ingress"],ingress=[rule]),"networking.k8s.io/v1")
